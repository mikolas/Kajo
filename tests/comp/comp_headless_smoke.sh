#!/usr/bin/env bash
# kajo-comp headless smoke test (meson test 'comp-headless').
# Runs the compositor on the wlroots headless backend with the pixman renderer
# (no GPU needed) and checks: required globals, client churn, exit-status
# propagation, missing command, and SIGTERM shutdown.
# Usage: comp_headless_smoke.sh KAJO_COMP TEST_CLIENT
set -u
KC="$1"
CL="$2"
fail=0
export WLR_BACKENDS=headless WLR_RENDERER="${WLR_RENDERER:-pixman}" WLR_LIBINPUT_NO_DEVICES=1
export KAJO_COMP_NO_XWAYLAND=1
export KAJO_DEFAULTS_DIR="$(cd "$(dirname "$0")/../../data/defaults" && pwd)"
unset WAYLAND_DISPLAY DISPLAY WAYLAND_SOCKET KAJO_COMP_SOCKET NIRI_SOCKET KAJO_CONFIG_DIR
# Private runtime/state dirs so the test never touches the user's live sockets or session logs
RT="$(mktemp -d)"
export XDG_RUNTIME_DIR="$RT"
export XDG_STATE_HOME="$RT/state"
trap 'rm -rf "$RT"' EXIT

check() { # name expected actual
    if [ "$2" = "$3" ]; then echo "ok - $1"; else echo "not ok - $1 (want $2, got $3)"; fail=1; fi
}

timeout 30 "$KC" -q --exit-with-command -- "$CL" globals \
    wl_compositor wl_subcompositor wl_shm wl_seat wl_output wl_data_device_manager \
    zwp_primary_selection_device_manager_v1 wp_viewporter wp_single_pixel_buffer_manager_v1 \
    wp_fractional_scale_manager_v1 wp_presentation xdg_wm_base zxdg_decoration_manager_v1 \
    zwlr_layer_shell_v1 ext_session_lock_manager_v1 ext_idle_notifier_v1 \
    zwp_idle_inhibit_manager_v1 zwlr_output_power_manager_v1 \
    zwp_input_method_manager_v2 zwp_text_input_manager_v3 zwp_virtual_keyboard_manager_v1 \
    zwp_pointer_constraints_v1 zwp_relative_pointer_manager_v1 zwp_pointer_gestures_v1 \
    zxdg_exporter_v2 zxdg_importer_v2 xdg_wm_dialog_v1 xdg_activation_v1 \
    zwp_keyboard_shortcuts_inhibit_manager_v1 zwp_tablet_manager_v2 \
    zwlr_screencopy_manager_v1 zwlr_export_dmabuf_manager_v1 \
    ext_image_copy_capture_manager_v1 ext_output_image_capture_source_manager_v1 \
    ext_foreign_toplevel_image_capture_source_manager_v1 \
    zwlr_output_manager_v1 zxdg_output_manager_v1 \
    zwlr_foreign_toplevel_manager_v1 ext_foreign_toplevel_list_v1 \
    wp_alpha_modifier_v1 wp_tearing_control_manager_v1 \
    wp_security_context_manager_v1
check "required globals advertised" 0 $?

timeout 30 "$KC" -q --exit-with-command -- "$CL" windows 6
check "xdg_toplevel map/configure/decoration/popup/fullscreen lifecycle" 0 $?

timeout 30 "$KC" -q --exit-with-command -- "$CL" shell
check "zwlr_layer_shell_v1 exclusive zone + ext_session_lock_v1 lifecycle" 0 $?

# Phase 2d + Phase 3: IPC (`kajo-comp msg`), hot-reload, in-compositor switcher & screenshot UI
CFG_DIR="$RT/kajo"
SHOT_DIR="$RT/shots"
mkdir -p "$CFG_DIR/conf.d" "$SHOT_DIR"
cat > "$CFG_DIR/comp.toml" <<EOF
[layout]
gap_px = 10

[screenshots]
path = "$SHOT_DIR/shot-%Y%m%d-%H%M%S.png"
copy_to_clipboard = true
show_notification = true
include_window_border = true
EOF
export XDG_CONFIG_HOME="$RT"
timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    \"$KC\" msg get-outputs | grep -q '\"ok\"'
    \"$KC\" msg get-workspaces | grep -q '\"ok\"'
    \"$KC\" msg get-windows | grep -q '\"ok\"'
    \"$KC\" msg get-keyboard-layouts | grep -q '\"ok\"'
    \"$KC\" msg action switch-workspace idx=2 | grep -q '\"ok\"'
    \"$KC\" msg action switch-workspace idx=1 | grep -q '\"ok\"'
    \"$KC\" msg debug-mem | grep -q 'CompServer'
    printf '[comp.layout]\ngap_px = 14\n' > '$CFG_DIR/conf.d/10-test.toml'
    \"$KC\" msg action reload-config | grep -q '\"ok\"'

    # Subscribe to screenshot events in background
    \"$KC\" msg subscribe screenshots > '$RT/sub.log' &
    SUB_PID=\$!
    sleep 0.05

    # Spawn 3 mapped windows and wait for ready file
    \"$CL\" hold 3 '$RT/ready' &
    HOLD_PID=\$!
    for _ in \$(seq 50); do [ -f '$RT/ready' ] && break; sleep 0.05; done
    [ -f '$RT/ready' ]

    # Test interactive Alt-Tab switcher: open -> cancel (preserves focus), open -> confirm (changes focus)
    BEFORE_WINS=\$(\"${KC}\" msg get-windows)
    echo \"\$BEFORE_WINS\" | grep -q '\"title\":\"Kajo Test Window 3\".*\"is_focused\":true'
    \"$KC\" msg action next-window hold=true | grep -q '\"ok\"'
    \"$KC\" msg action switcher-cancel | grep -q '\"ok\"'
    \"$KC\" msg get-windows | grep -q '\"title\":\"Kajo Test Window 3\".*\"is_focused\":true'
    \"$KC\" msg action next-window hold=true | grep -q '\"ok\"'
    \"$KC\" msg action switcher-confirm | grep -q '\"ok\"'
    \"$KC\" msg get-windows | grep -q '\"title\":\"Kajo Test Window 2\".*\"is_focused\":true'

    # Exercise layout & window IPC actions end-to-end
    \"$KC\" msg action set-column-width delta=+10% | grep -q '\"ok\"'
    \"$KC\" msg action set-window-height delta=-10% | grep -q '\"ok\"'
    \"$KC\" msg action toggle-column-tabbed | grep -q '\"ok\"'
    \"$KC\" msg action toggle-column-tabbed | grep -q '\"ok\"'
    \"$KC\" msg action consume-or-expel-window-left | grep -q '\"ok\"'
    \"$KC\" msg action toggle-window-floating | grep -q '\"ok\"'
    \"$KC\" msg get-windows | grep -q '\"title\":\"Kajo Test Window 2\"[^}]*\"is_floating\":true'
    \"$KC\" msg action toggle-window-floating | grep -q '\"ok\"'
    \"$KC\" msg action focus-app app_id=org.kajo.TestClient | grep -q '\"ok\"'

    # Test screenshot-screen, screenshot-window, and interactive screenshot (cancel + confirm)
    \"$KC\" msg action screenshot-screen | grep -q '\"ok\"'
    \"$KC\" msg action screenshot-window | grep -q '\"ok\"'
    \"$KC\" msg action screenshot | grep -q '\"ok\"'
    \"$KC\" msg action screenshot-cancel | grep -q '\"ok\"'
    \"$KC\" msg action screenshot | grep -q '\"ok\"'
    \"$KC\" msg action screenshot-confirm | grep -q '\"ok\"'

    # Wait for async PNG writer threads to emit 3 ScreenshotSaved events
    for _ in \$(seq 60); do
        COUNT=\$(grep -c 'ScreenshotSaved' '$RT/sub.log' 2>/dev/null || true)
        [ \"\$COUNT\" -ge 3 ] && break
        sleep 0.05
    done
    COUNT=\$(grep -c 'ScreenshotSaved' '$RT/sub.log' 2>/dev/null || true)
    [ \"\$COUNT\" -eq 3 ]

    # Verify all 3 saved PNG files have valid PNG magic bytes and non-zero size
    PNG_COUNT=0
    for f in '$SHOT_DIR'/*.png; do
        [ -s \"\$f\" ]
        MAGIC=\$(head -c 8 \"\$f\" | od -An -tx1 | tr -d ' \n')
        [ \"\$MAGIC\" = '89504e470d0a1a0a' ]
        PNG_COUNT=\$((PNG_COUNT + 1))
    done
    [ \"\$PNG_COUNT\" -eq 3 ]

    rm -f '$RT/ready'
    wait \"\$HOLD_PID\" || true
    kill \"\$SUB_PID\" 2>/dev/null || true
"
check "kajo-comp msg IPC, reload-config, Alt-Tab switcher, and screenshot UI" 0 $?

# Attack-surface & rogue-client resilience: dynamic rule promotion, UTF-8 title clamping,
# virtual-keyboard/IMv2 lifecycle, and 96-socket IPC flood + float-cast overflow immunity
cat > "$CFG_DIR/rules.toml" << 'EOF'
[[rule]]
app_id = ['firefox$']
title = ['^picture-in-picture$']
floating = true

[[rule]]
title = ['(X+)+Y']
floating = true
EOF

timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    \"$CL\" rogue '$RT/rogue.ready' &
    ROGUE_PID=\$!
    for _ in \$(seq 50); do [ -f '$RT/rogue.ready' ] && break; sleep 0.05; done
    [ -f '$RT/rogue.ready' ]

    WINS=\$(\"${KC}\" msg get-windows)
    # 1. Verify firefox window dynamically promoted to floating on set_title('Picture-in-Picture')
    echo \"\$WINS\" | grep -q '\"title\":\"Picture-in-Picture\",\"app_id\":\"firefox\"[^}]*\"is_floating\":true'
    # 2. Verify 8192-byte title with 2-byte UTF-8 at byte 511..512 was truncated cleanly to 511 'X' chars
    python3 -c '
import json, sys
doc = json.loads(sys.argv[1])
oversized = [w for w in doc[\"ok\"][\"windows\"] if w[\"app_id\"] == \"org.kajo.Oversized\"]
assert len(oversized) == 1
assert len(oversized[0][\"title\"]) == 511
' \"\$WINS\"

    # 3. Flood IPC socket with 96 simultaneous connections + adversarial 1e300 numeric payloads
    python3 -c '
import os, socket
path = os.environ[\"KAJO_COMP_SOCKET\"]
socks = []
for _ in range(96):
    try:
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.setblocking(False)
        s.connect(path)
        s.send(b\"{\\\"cmd\\\":\\\"action\\\",\\\"name\\\":\\\"focus-window\\\",\\\"id\\\":1e300}\\n\")
        s.send(b\"{\\\"cmd\\\":\\\"action\\\",\\\"name\\\":\\\"switch-workspace\\\",\\\"idx\\\":1e300}\\n\")
        socks.append(s)
    except Exception:
        pass
for s in socks:
    s.close()
'
    # Compositor must remain responsive immediately after connection flood
    \"$KC\" msg get-workspaces | grep -q '\"ok\"'

    rm -f '$RT/rogue.ready'
    wait \"\$ROGUE_PID\" || true
"
check "rogue client churn, dynamic rule promotion, UTF-8 title cap, vkbd/IMv2 & IPC flood" 0 $?
rm -f "$CFG_DIR/rules.toml"

# Phase 4: Single-output selection (OUT1-OUT4), KMS cascade, transform rotation & systemd notify/watchdog
NOTIFY_SOCK="$RT/notify.sock"
NOTIFY_LOG="$RT/notify.log"
python3 -c "
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind('$NOTIFY_SOCK')
s.settimeout(10.0)
with open('$NOTIFY_LOG', 'w') as f:
    while True:
        try:
            data = s.recv(1024).decode('utf-8', 'replace')
            f.write(data + '\n')
            f.flush()
            if 'STOPPING=1' in data:
                break
        except Exception:
            break
" &
NPID=$!
for _ in $(seq 30); do [ -S "$NOTIFY_SOCK" ] && break; sleep 0.02; done

rm -f "$CFG_DIR/outputs.toml"
WLR_HEADLESS_OUTPUTS=2 NOTIFY_SOCKET="$NOTIFY_SOCK" KAJO_WATCHDOG_MS=40 KAJO_COMP_NO_DBUS_ENV=1 \
    timeout 30 "$KC" -q --session --exit-with-command -- sh -c "
    set -e
    OUTS=\$(\"${KC}\" msg get-outputs)
    echo \"\$OUTS\" | grep -q '\"name\":\"HEADLESS-2\"[^}]*\"active\":true'
    echo \"\$OUTS\" | grep -q '\"name\":\"HEADLESS-1\"[^}]*\"active\":false'

    # Switch primary output via [[output]] priority (OUT2)
    printf '[[output]]\nmatch = \"HEADLESS-1\"\n' > '$CFG_DIR/outputs.toml'
    \"$KC\" msg action reload-config | grep -q '\"ok\"'
    OUTS2=\$(\"${KC}\" msg get-outputs)
    echo \"\$OUTS2\" | grep -q '\"name\":\"HEADLESS-2\"[^}]*\"active\":false'
    echo \"\$OUTS2\" | grep -q '\"name\":\"HEADLESS-1\"[^}]*\"active\":true'

    # Posture transform rotation (OUT4 + §3.15.4)
    \"$KC\" msg action set-output-transform transform=90 | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"name\":\"HEADLESS-1\"[^}]*\"transform\":\"90\"'
    \"$KC\" msg action set-output-transform transform=normal | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"name\":\"HEADLESS-1\"[^}]*\"transform\":\"normal\"'

    # Atomic test-before-commit cascade (set-output-config)
    \"$KC\" msg action set-output-config scale=1.5 vrr=on-demand | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"name\":\"HEADLESS-1\"[^}]*\"vrr\":\"on-demand\"'

    # Stage 2 HDR IPC telemetry & set-output-hdr
    HDR_OUT=\$(\"${KC}\" msg get-outputs)
    echo \"\$HDR_OUT\" | grep -q '\"hdr_supported\":false'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_active\":false'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_policy\":\"off\"'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_reason\":'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_max_nits\":'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_peak_nits\":0'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_sdr_white_nits\":'
    echo \"\$HDR_OUT\" | grep -q '\"hdr_headroom\":'
    \"$KC\" msg action set-output-hdr hdr=auto hdr_peak_nits=617 | grep -q '\"ok\"'
    HDR_OUT2=\$(\"${KC}\" msg get-outputs)
    echo \"\$HDR_OUT2\" | grep -q '\"hdr_policy\":\"auto\"'
    echo \"\$HDR_OUT2\" | grep -q '\"hdr_peak_nits\":617'
    \"$KC\" msg action set-output-hdr hdr=off hdr_peak_nits=0 | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"hdr_policy\":\"off\"[^}]*\"hdr_peak_nits\":0'
    ! \"$KC\" msg action set-output-hdr hdr=bogus

    # HDR linear output brightness IPC
    echo \"\$HDR_OUT\" | grep -q '\"hdr_brightness\":1.000'
    \"$KC\" msg action set-output-brightness brightness=0.5 | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"hdr_brightness\":0.500'
    \"$KC\" msg action set-output-brightness brightness=1.0 | grep -q '\"ok\"'
    \"$KC\" msg get-outputs | grep -q '\"hdr_brightness\":1.000'
    ! \"$KC\" msg action set-output-brightness brightness=1.5
    ! \"$KC\" msg action set-output-brightness brightness=-0.1

    # Allow watchdog timer (40ms) to fire at least once
    sleep 0.12
"
P4_RC=$?
wait "$NPID" 2>/dev/null || true
grep -q 'READY=1' "$NOTIFY_LOG" && grep -q 'WATCHDOG=1' "$NOTIFY_LOG" && grep -q 'STOPPING=1' "$NOTIFY_LOG" || P4_RC=1
rm -f "$CFG_DIR/outputs.toml"
check "Phase 4 single-output priority, transform rotation, KMS cascade & systemd watchdog" 0 $P4_RC

# ── Phase 5: Greeter Mode, EX_SOFTWARE (70) Fallback Chain & kajo-session (§6.1–6.5) ──
GREETER_SOCK="$RT/greeter-dont-create.sock"
GREETER_CFG="$RT/comp-greeter.toml"
cat > "$GREETER_CFG" << 'EOF'
[input.keyboard]
xkb_layout = "us"

[[output]]
match = "HEADLESS-1"
scale = 2.0
EOF

WLR_HEADLESS_OUTPUTS=2 KAJO_COMP_SOCKET="$GREETER_SOCK" KAJO_GREETER_DPMS_MS=60 \
    timeout 30 "$KC" -q --greeter-mode --config "$GREETER_CFG" -- sh -c "
    set -e
    # IPC socket must NEVER be created in --greeter-mode
    [ ! -e '$GREETER_SOCK' ]
    # Allow 60ms DPMS blanking timer to fire cleanly
    sleep 0.10
"
check "Phase 5 --greeter-mode multi-output, no IPC socket & DPMS idle timer" 0 $?

# Missing XDG_RUNTIME_DIR or missing config or missing greeter binary -> exit 70 (EX_SOFTWARE)
env -u XDG_RUNTIME_DIR "$KC" -q --greeter-mode -- sh -c 'exit 0' 2>/dev/null
check "Phase 5 --greeter-mode without XDG_RUNTIME_DIR exits 70" 70 $?

"$KC" -q --greeter-mode --config "$RT/nonexistent-greeter.toml" -- sh -c 'exit 0' 2>/dev/null
check "Phase 5 --greeter-mode with invalid --config exits 70" 70 $?

"$KC" -q --greeter-mode -- /nonexistent/kajo-greeter-missing 2>/dev/null
check "Phase 5 --greeter-mode with missing greeter binary exits 70" 70 $?

# Verify kajo-greeter-session fallback chain (kajo-comp -> niri -> cage) and kajo-session CLI
REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
FAKE_BIN="$RT/fake-bin"
mkdir -p "$FAKE_BIN"
cat > "$FAKE_BIN/kajo-comp" << 'EOF'
#!/bin/sh
exit 70
EOF
cat > "$FAKE_BIN/niri" << 'EOF'
#!/bin/sh
exit 1
EOF
cat > "$FAKE_BIN/cage" << 'EOF'
#!/bin/sh
echo "cage-fallback:$*" > "$KAJO_FALLBACK_MARKER"
exit 0
EOF
chmod +x "$FAKE_BIN/kajo-comp" "$FAKE_BIN/niri" "$FAKE_BIN/cage"

KAJO_FALLBACK_MARKER="$RT/fallback.out" PATH="$FAKE_BIN:$PATH" \
    sh "$REPO_ROOT/data/greetd/kajo-greeter-session" --cmd kajo-session 2>/dev/null
FB_RC=$?
grep -q "cage-fallback:-s -- kajo-greeter" "$RT/fallback.out" || FB_RC=1
check "Phase 5 kajo-greeter-session 3-stage fallback chain" 0 $FB_RC

bash "$REPO_ROOT/data/session/kajo-session" --help >/dev/null
check "Phase 5 kajo-session --help" 0 $?

# ── Screenshot #1: Headless Vulkan + validation layers with window touching/overhanging screen edge ──
if WLR_BACKENDS=headless WLR_RENDERER=vulkan timeout 10 "$KC" -q --exit-with-command -- true >/dev/null 2>&1; then
    VK_SHOT_DIR="$RT/vk-shots"
    VK_CFG="$RT/vk-comp.toml"
    VK_LOG="$RT/vk-validation.log"
    mkdir -p "$VK_SHOT_DIR"
    cat > "$VK_CFG" <<EOF
[layout]
gaps_inner = 0
gaps_outer = 0
default_column_width = 0.75

[animations]
enabled = false

[screenshots]
path = "$VK_SHOT_DIR/vk-%Y%m%d-%H%M%S.png"
copy_to_clipboard = false
show_notification = true
include_window_border = true
EOF
    WLR_BACKENDS=headless WLR_RENDERER=vulkan \
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
    timeout 30 "$KC" --config "$VK_CFG" --exit-with-command -- sh -c "
        set -e
        \"$KC\" msg subscribe screenshots > '$RT/vk-sub.log' &
        VSUB_PID=\$!
        sleep 0.05

        \"$CL\" hold 2 '$RT/vk-ready' &
        VHOLD_PID=\$!
        for _ in \$(seq 50); do [ -f '$RT/vk-ready' ] && break; sleep 0.05; done
        [ -f '$RT/vk-ready' ]

        # Window 2 touches the right screen edge and Window 1 overhangs the left edge
        \"$KC\" msg action screenshot-screen | grep -q '\"ok\"'
        \"$KC\" msg action screenshot | grep -q '\"ok\"'
        \"$KC\" msg action screenshot-confirm | grep -q '\"ok\"'

        for _ in \$(seq 60); do
            C=\$(grep -c 'ScreenshotSaved' '$RT/vk-sub.log' 2>/dev/null || true)
            [ \"\$C\" -ge 2 ] && break
            sleep 0.05
        done
        C=\$(grep -c 'ScreenshotSaved' '$RT/vk-sub.log' 2>/dev/null || true)
        [ \"\$C\" -eq 2 ]

        python3 -c '
import glob, zlib, struct
pngs = sorted(glob.glob(\"$VK_SHOT_DIR/*.png\"))
assert len(pngs) == 2
with open(pngs[0], \"rb\") as f:
    data = f.read()
assert data[:8] == b\"\\x89PNG\\r\\n\\x1a\\n\"
pos = 8
w = h = 0
idat = bytearray()
while pos < len(data):
    ln, ctype = struct.unpack(\">I4s\", data[pos:pos+8])
    chunk = data[pos+8:pos+8+ln]
    pos += 12 + ln
    if ctype == b\"IHDR\":
        w, h = struct.unpack(\">II\", chunk[:8])
    elif ctype == b\"IDAT\":
        idat.extend(chunk)
raw = zlib.decompress(bytes(idat))
stride = w * 4
# Verify not solid #0078d4 blue and that window single-pixel color (0x22, 0x33, 0x44) is present
found_win = False
non_blue = False
prev = bytearray(stride)
for y in range(h):
    row_start = y * (stride + 1)
    filt = raw[row_start]
    cur = bytearray(raw[row_start + 1 : row_start + 1 + stride])
    if filt == 1:
        for i in range(4, stride): cur[i] = (cur[i] + cur[i - 4]) & 0xff
    elif filt == 2:
        for i in range(stride): cur[i] = (cur[i] + prev[i]) & 0xff
    elif filt == 3:
        for i in range(stride):
            a = cur[i - 4] if i >= 4 else 0
            cur[i] = (cur[i] + ((a + prev[i]) >> 1)) & 0xff
    elif filt == 4:
        for i in range(stride):
            a = cur[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            p = a + b - c
            pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
            cur[i] = (cur[i] + pr) & 0xff
    prev = cur
    for x in range(0, stride, 4):
        r, g, b = cur[x], cur[x+1], cur[x+2]
        if (r, g, b) != (0, 120, 212):
            non_blue = True
        if abs(r - 0x22) <= 2 and abs(g - 0x33) <= 2 and abs(b - 0x44) <= 2:
            found_win = True
assert non_blue, \"Screenshot is solid #0078d4 blue!\"
assert found_win, \"Single-pixel client window color (0x22, 0x33, 0x44) missing from screenshot!\"
'

        rm -f '$RT/vk-ready'
        wait \"\$VHOLD_PID\" || true
        kill \"\$VSUB_PID\" 2>/dev/null || true
    " >"$VK_LOG" 2>&1
    VK_RC=$?
    if grep -q "VUID-vkCmdClearAttachments" "$VK_LOG" 2>/dev/null; then
        echo "Found VUID-vkCmdClearAttachments in Vulkan validation log:" >&2
        grep "VUID-vkCmdClearAttachments" "$VK_LOG" >&2
        VK_RC=1
    fi
    check "Vulkan headless screenshot-screen with edge/overhanging window (no VUID-vkCmdClearAttachments)" 0 $VK_RC
fi

# ── IPC Socket Ownership (#7-#10): two instances against one XDG_RUNTIME_DIR ──
SOCK_RT="$RT/ipc-own"
mkdir -p "$SOCK_RT/kajo"
printf '[layout]\ngaps_inner = 8\n' > "$SOCK_RT/kajo/comp.toml"
INST1_READY="$SOCK_RT/inst1.ready"
INST1_DONE="$SOCK_RT/inst1.done"
INST2_READY="$SOCK_RT/inst2.ready"
INST2_DONE="$SOCK_RT/inst2.done"

XDG_RUNTIME_DIR="$SOCK_RT" XDG_CONFIG_HOME="$SOCK_RT" \
    timeout 30 "$KC" -q --exit-with-command -- sh -c "
        touch '$INST1_READY'
        while [ ! -f '$INST1_DONE' ]; do sleep 0.03; done
    " >/dev/null 2>&1 &
INST1_PID=$!

IPC_OWN_RC=0
for _ in $(seq 60); do [ -f "$INST1_READY" ] && break; sleep 0.03; done
[ -f "$INST1_READY" ] || IPC_OWN_RC=1

# Instance 1 is reachable before Instance 2 starts
XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces | grep -q '"ok"' || IPC_OWN_RC=1

# Start Instance 2 against the same XDG_RUNTIME_DIR (no WAYLAND_DISPLAY -> targets same kajo-comp.sock)
XDG_RUNTIME_DIR="$SOCK_RT" XDG_CONFIG_HOME="$SOCK_RT" \
    timeout 30 "$KC" -q --exit-with-command -- sh -c "
        touch '$INST2_READY'
        while [ ! -f '$INST2_DONE' ]; do sleep 0.03; done
    " >/dev/null 2>&1 &
INST2_PID=$!

for _ in $(seq 60); do [ -f "$INST2_READY" ] && break; sleep 0.03; done
[ -f "$INST2_READY" ] || IPC_OWN_RC=1

# Instance 1 must stay reachable while Instance 2 is running (#7)
XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces | grep -q '"ok"' || IPC_OWN_RC=1

# Exit Instance 2; its destructor must NOT delete Instance 1's socket (#8)
touch "$INST2_DONE"
wait "$INST2_PID" 2>/dev/null || true

# Instance 1 must stay reachable after Instance 2 exits (#8)
XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces | grep -q '"ok"' || IPC_OWN_RC=1

# Replace socket file with a stale dead socket and trigger reload; Instance 1 must rebind (#9)
python3 -c "
import os, socket
p = '$SOCK_RT/kajo-comp.sock'
os.unlink(p)
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(p)
s.close()
" || IPC_OWN_RC=1
printf '[layout]\ngaps_inner = 12\n' > "$SOCK_RT/kajo/comp.toml"
for _ in $(seq 40); do
    if XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces 2>/dev/null | grep -q '"ok"'; then
        break
    fi
    sleep 0.05
done
XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces | grep -q '"ok"' || IPC_OWN_RC=1

# Nested instance (WAYLAND_DISPLAY set at startup) uses kajo-comp-<pid>.sock and exports KAJO_COMP_SOCKET (#10)
XDG_RUNTIME_DIR="$SOCK_RT" XDG_CONFIG_HOME="$SOCK_RT" WAYLAND_DISPLAY="wayland-host-fake" \
    timeout 30 "$KC" -q --exit-with-command -- sh -c "
        set -e
        case \"\$KAJO_COMP_SOCKET\" in
            '$SOCK_RT'/kajo-comp-*.sock) ;;
            *) exit 1 ;;
        esac
        \"$KC\" msg get-workspaces | grep -q '\"ok\"'
    " || IPC_OWN_RC=1

# Instance 1 is still reachable after nested instance exits
XDG_RUNTIME_DIR="$SOCK_RT" "$KC" msg get-workspaces | grep -q '"ok"' || IPC_OWN_RC=1

touch "$INST1_DONE"
wait "$INST1_PID" 2>/dev/null || true
check "IPC socket ownership (#7-#10): live socket protection, safe destructor, stale rebind & nested pid socket" 0 $IPC_OWN_RC

timeout 60 "$KC" -q --exit-with-command -- "$CL" churn 200
check "200 connect/disconnect cycles" 0 $?

timeout 30 "$KC" -q --exit-with-command -- sh -c 'exit 7'
check "command exit status is propagated" 7 $?

timeout 30 "$KC" -q --exit-with-command -- /nonexistent/kajo-comp-test-binary
check "missing command exits 127" 127 $?

# Clients run in their own session and outlive the compositor by design (spec §7.5.4),
# so the child must not hold the test's stdout open and is killed afterwards.
marker="$RT/child.pid"
timeout 30 "$KC" -q -- sh -c "echo \$\$ > '$marker'; exec sleep 60" >/dev/null 2>&1 &
pid=$!
for _ in $(seq 50); do [ -s "$marker" ] && break; sleep 0.1; done
kill -TERM "$pid"
wait "$pid"
check "SIGTERM shuts down with status 0" 0 $?
child="$(cat "$marker" 2>/dev/null)"
if [ -n "$child" ] && kill -0 "$child" 2>/dev/null; then
    echo "ok - client survives compositor shutdown (own session)"
    kill "$child"
else
    echo "not ok - client did not survive compositor shutdown"; fail=1
fi

# Lazy XWayland must export DISPLAY immediately to spawned clients (before any X11 client connects),
# and unset DISPLAY when [xwayland] enabled = false.
if command -v Xwayland >/dev/null 2>&1; then
    XW_RC=0
    env -u KAJO_COMP_NO_XWAYLAND -u DISPLAY \
        timeout 30 "$KC" -q --exit-with-command -- sh -c '
            case "$DISPLAY" in
                :[0-9]*) exit 0 ;;
                *) echo "expected DISPLAY=:<N>, got: [$DISPLAY]" >&2; exit 1 ;;
            esac
        ' || XW_RC=1
    check "lazy XWayland exports DISPLAY to spawned clients" 0 $XW_RC

    XW_OFF_CFG="$RT/xw-off"
    mkdir -p "$XW_OFF_CFG/kajo"
    printf '[xwayland]\nenabled = false\n' > "$XW_OFF_CFG/kajo/comp.toml"
    XW_OFF_RC=0
    env -u KAJO_COMP_NO_XWAYLAND -u DISPLAY XDG_CONFIG_HOME="$XW_OFF_CFG" \
        timeout 30 "$KC" -q --exit-with-command -- sh -c '
            test -z "$DISPLAY"
        ' || XW_OFF_RC=1
    check "xwayland.enabled = false leaves DISPLAY unset" 0 $XW_OFF_RC
fi

# Zoomed overview IPC toggle with a mapped client window (multiple rebuild cycles)
OV_RC=0
timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    \"$CL\" hold 1 '$RT/ov.ready' >/dev/null 2>&1 &
    PID=\$!
    for _ in \$(seq 50); do [ -f '$RT/ov.ready' ] && break; sleep 0.02; done
    [ -f '$RT/ov.ready' ]
    for _ in 1 2 3 4 5; do
        \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
        sleep 0.05
        \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
        sleep 0.02
    done
    \"$KC\" msg get-windows | grep -q '\"ok\"'
    rm -f '$RT/ov.ready'
    wait \"\$PID\" || true
" || OV_RC=1
check "toggle-overview IPC opens and closes cleanly across rebuild cycles" 0 $OV_RC

# Regression: abrupt client exit while overview is open must detach mirror without UAF
OV_EXIT_RC=0
timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    \"$CL\" hold 1 '$RT/ov-exit.ready' >/dev/null 2>&1 &
    PID=\$!
    for _ in \$(seq 50); do [ -f '$RT/ov-exit.ready' ] && break; sleep 0.02; done
    [ -f '$RT/ov-exit.ready' ]
    \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
    sleep 0.05
    kill -9 \"\$PID\" 2>/dev/null || true
    wait \"\$PID\" 2>/dev/null || true
    sleep 0.1
    \"$KC\" msg get-windows | grep -q '\"ok\"'
    \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
    rm -f '$RT/ov-exit.ready'
" || OV_EXIT_RC=1
check "client exit while overview is open detaches mirror cleanly" 0 $OV_EXIT_RC

# Regression: compositor shutdown while overview is open must tear down overview before clients
OV_SHUT_RC=0
timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    \"$CL\" hold 1 '$RT/ov-shut.ready' >/dev/null 2>&1 &
    PID=\$!
    for _ in \$(seq 50); do [ -f '$RT/ov-shut.ready' ] && break; sleep 0.02; done
    [ -f '$RT/ov-shut.ready' ]
    \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
    sleep 0.05
    # Exit command while client and overview remain open; kajo-comp shuts down immediately.
" || OV_SHUT_RC=1
rm -f "$RT/ov-shut.ready"
check "compositor shutdown while overview is open exits cleanly" 0 $OV_SHUT_RC

# Regression: disabling XWayland via reload-config while overview is open
if command -v Xwayland >/dev/null 2>&1; then
    OV_XW_CFG="$RT/ov-xw-cfg"
    mkdir -p "$OV_XW_CFG/kajo"
    printf '[xwayland]\nenabled = true\n' > "$OV_XW_CFG/kajo/comp.toml"
    OV_XW_RC=0
    env -u KAJO_COMP_NO_XWAYLAND -u DISPLAY XDG_CONFIG_HOME="$OV_XW_CFG" \
        timeout 30 "$KC" -q --exit-with-command -- sh -c "
            set -e
            \"$CL\" hold 1 '$RT/ov-xw-wl.ready' >/dev/null 2>&1 &
            WL_PID=\$!
            for _ in \$(seq 50); do [ -f '$RT/ov-xw-wl.ready' ] && break; sleep 0.02; done
            [ -f '$RT/ov-xw-wl.ready' ]

            # Open a minimal X11 window over DISPLAY so XWayland maps a real surface in overview.
            X11_PID=''
            if command -v python3 >/dev/null 2>&1 && [ -n \"\$DISPLAY\" ]; then
                python3 -c '
import os, socket, struct, time
disp = os.environ[\"DISPLAY\"].lstrip(\":\").split(\".\")[0]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(f\"/tmp/.X11-unix/X{disp}\")
s.sendall(struct.pack(\"<BxHHHHxx\", ord(\"l\"), 11, 0, 0, 0))
hdr = s.recv(8)
if len(hdr) == 8 and hdr[0] == 1:
    extra = struct.unpack(\"<H\", hdr[6:8])[0] * 4
    body = b\"\"
    while len(body) < extra:
        chunk = s.recv(extra - len(body))
        if not chunk:
            break
        body += chunk
    rid_base, rid_mask = struct.unpack(\"<II\", body[4:12])
    vlen = struct.unpack(\"<H\", body[16:18])[0]
    nfmt = body[21]
    off = 32 + ((vlen + 3) & ~3) + nfmt * 8
    root_win = struct.unpack(\"<I\", body[off:off+4])[0]
    wid = rid_base | 1
    # CreateWindow (opcode 1) + MapWindow (opcode 8)
    s.sendall(struct.pack(\"<BBHIIhhhhHHI\", 1, 0, 8, wid, root_win, 0, 0, 200, 150, 0, 1, 0))
    s.sendall(struct.pack(\"<BxHI\", 8, 2, wid))
    open(\"$RT/ov-xw-x11.ready\", \"w\").close()
    time.sleep(10)
' >/dev/null 2>&1 &
                X11_PID=\$!
                for _ in \$(seq 100); do [ -f '$RT/ov-xw-x11.ready' ] && break; sleep 0.05; done
            fi

            \"$KC\" msg action toggle-overview | grep -q '\"ok\"'
            sleep 0.05
            printf '[xwayland]\nenabled = false\n' > '$OV_XW_CFG/kajo/comp.toml'
            \"$KC\" msg action reload-config | grep -q '\"ok\"'
            sleep 0.1
            \"$KC\" msg get-windows | grep -q '\"ok\"'
            \"$KC\" msg action toggle-overview | grep -q '\"ok\"'

            rm -f '$RT/ov-xw-wl.ready' '$RT/ov-xw-x11.ready'
            [ -n \"\$X11_PID\" ] && kill \"\$X11_PID\" 2>/dev/null || true
            wait \"\$WL_PID\" 2>/dev/null || true
            [ -n \"\$X11_PID\" ] && wait \"\$X11_PID\" 2>/dev/null || true
        " || OV_XW_RC=1
    check "disabling XWayland while overview is open clears mirrors cleanly" 0 $OV_XW_RC

    # Regression: Wine/Proton XWayland ICCCM Globally Active (WM_TAKE_FOCUS) + maximized tiled main
    # window + modal/non-modal floating dialogs must keep X11 stacking in sync with wlr_scene,
    # preserve _NET_WM_STATE_MAXIMIZED_*, avoid WM_TAKE_FOCUS/ConfigureNotify storms, and honor
    # same-client focus redirection and modal parent-steal protection.
    WINE_XW_CFG="$RT/wine-xw-cfg"
    mkdir -p "$WINE_XW_CFG/kajo"
    cat > "$WINE_XW_CFG/kajo/comp.toml" << 'EOF'
[animations]
enabled = false
[xwayland]
enabled = true
EOF
    cat > "$RT/wine_xw_test.py" << 'PY'
import ctypes, json, os, socket, sys, time

x11 = ctypes.CDLL("libX11.so.6")
x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
x11.XOpenDisplay.restype = ctypes.c_void_p
x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
x11.XDefaultRootWindow.restype = ctypes.c_ulong
x11.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong,
]
x11.XCreateSimpleWindow.restype = ctypes.c_ulong
x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
x11.XInternAtom.restype = ctypes.c_ulong
x11.XChangeProperty.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong,
    ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_int,
]
x11.XGetWindowProperty.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_long, ctypes.c_long,
    ctypes.c_int, ctypes.c_ulong, ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_void_p),
]
x11.XFree.argtypes = [ctypes.c_void_p]
x11.XSelectInput.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_long]
x11.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x11.XUnmapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x11.XDestroyWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x11.XMoveResizeWindow.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
]
x11.XResizeWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_uint, ctypes.c_uint]
x11.XSetInputFocus.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
x11.XPending.argtypes = [ctypes.c_void_p]
x11.XPending.restype = ctypes.c_int
x11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
x11.XSendEvent.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_long, ctypes.c_void_p]
x11.XQueryTree.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)),
    ctypes.POINTER(ctypes.c_uint),
]

class XClientMessageEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int),
        ("display", ctypes.c_void_p),
        ("window", ctypes.c_ulong),
        ("message_type", ctypes.c_ulong),
        ("format", ctypes.c_int),
        ("data_l", ctypes.c_long * 5),
    ]

class XSetWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("background_pixmap", ctypes.c_ulong),
        ("background_pixel", ctypes.c_ulong),
        ("border_pixmap", ctypes.c_ulong),
        ("border_pixel", ctypes.c_ulong),
        ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int),
        ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong),
        ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int),
        ("event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int),
        ("colormap", ctypes.c_ulong),
        ("cursor", ctypes.c_ulong),
    ]

x11.XChangeWindowAttributes.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.POINTER(XSetWindowAttributes),
]

class XConfigureEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int),
        ("display", ctypes.c_void_p),
        ("event", ctypes.c_ulong),
        ("window", ctypes.c_ulong),
        ("x", ctypes.c_int),
        ("y", ctypes.c_int),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("border_width", ctypes.c_int),
        ("above", ctypes.c_ulong),
        ("override_redirect", ctypes.c_int),
    ]

class XEvent(ctypes.Union):
    _fields_ = [
        ("type", ctypes.c_int),
        ("xclient", XClientMessageEvent),
        ("xconfigure", XConfigureEvent),
        ("pad", ctypes.c_long * 24),
    ]

def ipc(payload):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.environ["KAJO_COMP_SOCKET"])
    s.sendall((json.dumps(payload) + "\n").encode())
    out = b""
    while not out.endswith(b"\n"):
        chunk = s.recv(4096)
        if not chunk:
            break
        out += chunk
    s.close()
    return json.loads(out.decode())

dpy = x11.XOpenDisplay(None)
assert dpy, "XOpenDisplay failed"
root = x11.XDefaultRootWindow(dpy)

def atom(name):
    return x11.XInternAtom(dpy, name.encode(), 0)

XA_ATOM = 4
XA_CARDINAL = 6
XA_WINDOW = 33
XA_STRING = 31
XA_WM_NAME = 39
XA_WM_HINTS = 35
XA_WM_TRANSIENT_FOR = 68
PropModeReplace = 0
StructureNotifyMask = 1 << 17
FocusChangeMask = 1 << 21
SubstructureRedirectMask = 1 << 20
SubstructureNotifyMask = 1 << 19
CWOverrideRedirect = 1 << 9
ClientMessage = 33
ConfigureNotify = 22

WM_PROTOCOLS = atom("WM_PROTOCOLS")
WM_TAKE_FOCUS = atom("WM_TAKE_FOCUS")
WM_DELETE_WINDOW = atom("WM_DELETE_WINDOW")
NET_WM_PID = atom("_NET_WM_PID")
NET_WM_STATE = atom("_NET_WM_STATE")
NET_WM_STATE_MAXIMIZED_VERT = atom("_NET_WM_STATE_MAXIMIZED_VERT")
NET_WM_STATE_MAXIMIZED_HORZ = atom("_NET_WM_STATE_MAXIMIZED_HORZ")
NET_WM_STATE_MODAL = atom("_NET_WM_STATE_MODAL")
NET_WM_STATE_FOCUSED = atom("_NET_WM_STATE_FOCUSED")
NET_WM_WINDOW_TYPE = atom("_NET_WM_WINDOW_TYPE")
NET_WM_WINDOW_TYPE_DIALOG = atom("_NET_WM_WINDOW_TYPE_DIALOG")
NET_ACTIVE_WINDOW = atom("_NET_ACTIVE_WINDOW")

def set_title(w, title):
    b = title.encode()
    x11.XChangeProperty(dpy, w, XA_WM_NAME, XA_STRING, 8, PropModeReplace, b, len(b))

def set_globally_active(w):
    # WM_HINTS: flags = InputHint (1), input = False (0) + _NET_WM_PID like Wine winex11.so
    hints = (ctypes.c_ulong * 9)(1, 0, 1, 0, 0, 0, 0, 0, 0)
    x11.XChangeProperty(dpy, w, XA_WM_HINTS, XA_WM_HINTS, 32, PropModeReplace, hints, 9)
    protos = (ctypes.c_ulong * 2)(WM_TAKE_FOCUS, WM_DELETE_WINDOW)
    x11.XChangeProperty(dpy, w, WM_PROTOCOLS, XA_ATOM, 32, PropModeReplace, protos, 2)
    pid_arr = (ctypes.c_ulong * 1)(os.getpid())
    x11.XChangeProperty(dpy, w, NET_WM_PID, XA_CARDINAL, 32, PropModeReplace, pid_arr, 1)

def get_window_prop(w, prop):
    actual_type = ctypes.c_ulong()
    actual_fmt = ctypes.c_int()
    nitems = ctypes.c_ulong()
    bytes_after = ctypes.c_ulong()
    data_ptr = ctypes.c_void_p()
    rc = x11.XGetWindowProperty(
        dpy, w, prop, 0, 4, 0, XA_WINDOW,
        ctypes.byref(actual_type), ctypes.byref(actual_fmt),
        ctypes.byref(nitems), ctypes.byref(bytes_after), ctypes.byref(data_ptr),
    )
    val = 0
    if rc == 0 and data_ptr.value and nitems.value > 0:
        arr = ctypes.cast(data_ptr, ctypes.POINTER(ctypes.c_ulong))
        val = arr[0]
    if data_ptr.value:
        x11.XFree(data_ptr)
    return val

def get_atom_prop(w, prop):
    actual_type = ctypes.c_ulong()
    actual_fmt = ctypes.c_int()
    nitems = ctypes.c_ulong()
    bytes_after = ctypes.c_ulong()
    data_ptr = ctypes.c_void_p()
    rc = x11.XGetWindowProperty(
        dpy, w, prop, 0, 64, 0, XA_ATOM,
        ctypes.byref(actual_type), ctypes.byref(actual_fmt),
        ctypes.byref(nitems), ctypes.byref(bytes_after), ctypes.byref(data_ptr),
    )
    res = []
    if rc == 0 and data_ptr.value and nitems.value > 0:
        arr = ctypes.cast(data_ptr, ctypes.POINTER(ctypes.c_ulong))
        res = [arr[i] for i in range(nitems.value)]
    if data_ptr.value:
        x11.XFree(data_ptr)
    return res

def drain_events(wait_s=0.08):
    deadline = time.monotonic() + wait_s
    take_focus_wins = []
    cfg_count = 0
    ev = XEvent()
    while True:
        x11.XSync(dpy, 0)
        while x11.XPending(dpy) > 0:
            x11.XNextEvent(dpy, ctypes.byref(ev))
            if (ev.type == ClientMessage and ev.xclient.message_type == WM_PROTOCOLS and
                    (ev.xclient.data_l[0] & 0xFFFFFFFF) == WM_TAKE_FOCUS):
                take_focus_wins.append(ev.xclient.window)
            elif ev.type == ConfigureNotify:
                cfg_count += 1
        if time.monotonic() >= deadline:
            break
        time.sleep(0.01)
    return take_focus_wins, cfg_count

def root_stack_order():
    r_ret = ctypes.c_ulong()
    p_ret = ctypes.c_ulong()
    children_ptr = ctypes.POINTER(ctypes.c_ulong)()
    nchildren = ctypes.c_uint()
    x11.XQueryTree(
        dpy, root, ctypes.byref(r_ret), ctypes.byref(p_ret),
        ctypes.byref(children_ptr), ctypes.byref(nchildren),
    )
    res = [children_ptr[i] for i in range(nchildren.value)] if nchildren.value > 0 else []
    if children_ptr:
        x11.XFree(ctypes.cast(children_ptr, ctypes.c_void_p))
    return res

def wait_for_titles(expected_count):
    for _ in range(150):
        wins = ipc({"cmd": "get-windows"})["ok"]["windows"]
        if len(wins) == expected_count and all(w.get("title") for w in wins):
            return {w["title"]: w for w in wins}
        time.sleep(0.02)
    raise AssertionError(f"timed out waiting for {expected_count} mapped windows, got {wins}")

# 1. Map Globally Active maximized main window (Ableton-like)
w_main = x11.XCreateSimpleWindow(dpy, root, 0, 0, 900, 600, 0, 0, 0)
x11.XSelectInput(dpy, w_main, StructureNotifyMask | FocusChangeMask)
set_title(w_main, "ableton-main")
set_globally_active(w_main)
max_atoms = (ctypes.c_ulong * 2)(NET_WM_STATE_MAXIMIZED_VERT, NET_WM_STATE_MAXIMIZED_HORZ)
x11.XChangeProperty(dpy, w_main, NET_WM_STATE, XA_ATOM, 32, PropModeReplace, max_atoms, 2)
x11.XMapWindow(dpy, w_main)
x11.XSync(dpy, 0)
by_title = wait_for_titles(1)
tf_wins, _ = drain_events(0.10)
assert "ableton-main" in by_title and not by_title["ableton-main"]["is_floating"]
assert by_title["ableton-main"]["is_focused"]
# WM_TAKE_FOCUS must be offered once (not spammed) and _NET_WM_STATE_MAXIMIZED_* preserved!
assert tf_wins.count(w_main) == 1, f"expected 1 WM_TAKE_FOCUS on main map, got {tf_wins}"
st_atoms = get_atom_prop(w_main, NET_WM_STATE)
assert NET_WM_STATE_MAXIMIZED_HORZ in st_atoms and NET_WM_STATE_MAXIMIZED_VERT in st_atoms, \
    f"tiled maximized _NET_WM_STATE was stripped: {st_atoms}"

# Client responds to WM_TAKE_FOCUS
x11.XSetInputFocus(dpy, w_main, 1, 0)
drain_events(0.06)

# 2. Tiled ConfigureRequest must reply cleanly with 1 ConfigureNotify and 0 WM_TAKE_FOCUS spam
x11.XMoveResizeWindow(dpy, w_main, 40, 40, 640, 480)
tf_after_cfg, cfg_cnt = drain_events(0.10)
assert len(tf_after_cfg) == 0, f"ConfigureRequest spammed WM_TAKE_FOCUS: {tf_after_cfg}"
assert 1 <= cfg_cnt <= 2, f"ConfigureRequest triggered ConfigureNotify storm: {cfg_cnt}"

# 3. Untyped override-redirect tooltip map + unmap must not spam WM_TAKE_FOCUS
w_tip = x11.XCreateSimpleWindow(dpy, root, 100, 100, 120, 30, 0, 0, 0)
swa = XSetWindowAttributes()
swa.override_redirect = 1
x11.XChangeWindowAttributes(dpy, w_tip, CWOverrideRedirect, ctypes.byref(swa))
x11.XMapWindow(dpy, w_tip)
tf_tip_map, _ = drain_events(0.06)
x11.XUnmapWindow(dpy, w_tip)
tf_tip_unmap, _ = drain_events(0.06)
x11.XDestroyWindow(dpy, w_tip)
assert len(tf_tip_map) == 0 and len(tf_tip_unmap) == 0, \
    f"OR tooltip thrashed WM_TAKE_FOCUS: map={tf_tip_map}, unmap={tf_tip_unmap}"

# 4. Map Globally Active modal confirmation dialog (Super+Q quit prompt)
w_dlg = x11.XCreateSimpleWindow(dpy, root, 200, 200, 360, 140, 0, 0, 0)
x11.XSelectInput(dpy, w_dlg, StructureNotifyMask | FocusChangeMask)
set_title(w_dlg, "ableton-confirm")
set_globally_active(w_dlg)
parent_arr = (ctypes.c_ulong * 1)(w_main)
x11.XChangeProperty(dpy, w_dlg, XA_WM_TRANSIENT_FOR, XA_WINDOW, 32, PropModeReplace, parent_arr, 1)
dlg_type = (ctypes.c_ulong * 1)(NET_WM_WINDOW_TYPE_DIALOG)
x11.XChangeProperty(dpy, w_dlg, NET_WM_WINDOW_TYPE, XA_ATOM, 32, PropModeReplace, dlg_type, 1)
modal_arr = (ctypes.c_ulong * 1)(NET_WM_STATE_MODAL)
x11.XChangeProperty(dpy, w_dlg, NET_WM_STATE, XA_ATOM, 32, PropModeReplace, modal_arr, 1)
x11.XMapWindow(dpy, w_dlg)
x11.XSync(dpy, 0)
by_title = wait_for_titles(2)
tf_dlg, _ = drain_events(0.10)
x11.XSetInputFocus(dpy, w_dlg, 1, 0)
drain_events(0.08)

by_title = wait_for_titles(2)
assert by_title["ableton-confirm"]["is_floating"], "modal dialog did not open floating"
assert by_title["ableton-confirm"]["is_focused"], "modal dialog is not focused"

# X11 server stacking order (XQueryTree) MUST have floating w_dlg ABOVE tiled w_main!
stack = root_stack_order()
assert w_main in stack and w_dlg in stack, f"windows missing from root tree: {stack}"
assert stack.index(w_dlg) > stack.index(w_main), \
    f"floating modal dialog stacked BELOW tiled main window in X11! stack={stack}"

# Parent trying to steal focus via _NET_ACTIVE_WINDOW or IPC focus-window must NOT unfocus or bury modal dialog
cm = XEvent()
cm.xclient.type = ClientMessage
cm.xclient.window = w_main
cm.xclient.message_type = NET_ACTIVE_WINDOW
cm.xclient.format = 32
cm.xclient.data_l[0] = 1
x11.XSendEvent(dpy, root, 0, SubstructureRedirectMask | SubstructureNotifyMask, ctypes.byref(cm))
drain_events(0.08)
ipc({"cmd": "action", "name": "focus-window", "id": by_title["ableton-main"]["id"]})
drain_events(0.08)

by_title = wait_for_titles(2)
assert by_title["ableton-confirm"]["is_focused"], "parent stole focus from its active modal dialog"
stack = root_stack_order()
assert stack.index(w_dlg) > stack.index(w_main), \
    f"modal dialog buried below main window after parent activate attempt! stack={stack}"

# Close modal dialog -> focus returns cleanly to main window
x11.XUnmapWindow(dpy, w_dlg)
x11.XDestroyWindow(dpy, w_dlg)
drain_events(0.12)
by_title = wait_for_titles(1)
assert by_title["ableton-main"]["is_focused"]

# 5. Non-modal floating transient window (e.g. VST plugin): focusing tiled main window must keep
# floating VST ABOVE tiled main window in X11 stacking order, and same-client XSetInputFocus to
# VST must sync compositor layout focus to VST!
w_vst = x11.XCreateSimpleWindow(dpy, root, 260, 180, 420, 260, 0, 0, 0)
x11.XSelectInput(dpy, w_vst, StructureNotifyMask | FocusChangeMask)
set_title(w_vst, "ableton-vst")
set_globally_active(w_vst)
x11.XChangeProperty(dpy, w_vst, XA_WM_TRANSIENT_FOR, XA_WINDOW, 32, PropModeReplace, parent_arr, 1)
x11.XMapWindow(dpy, w_vst)
x11.XSync(dpy, 0)
by_title = wait_for_titles(2)
drain_events(0.10)
x11.XSetInputFocus(dpy, w_vst, 1, 0)
drain_events(0.08)

by_title = wait_for_titles(2)
assert by_title["ableton-vst"]["is_floating"] and by_title["ableton-vst"]["is_focused"]

# Focus tiled main window via IPC: main receives WM_TAKE_FOCUS, accepts it, and floating VST stays ABOVE main!
ipc({"cmd": "action", "name": "focus-window", "id": by_title["ableton-main"]["id"]})
tf_main_refocus, _ = drain_events(0.10)
assert w_main in tf_main_refocus, f"expected WM_TAKE_FOCUS offer to w_main, got {tf_main_refocus}"
x11.XSetInputFocus(dpy, w_main, 1, 0)
drain_events(0.08)
by_title = wait_for_titles(2)
assert by_title["ableton-main"]["is_focused"], "could not focus tiled main window with non-modal child"
stack = root_stack_order()
assert stack.index(w_vst) > stack.index(w_main), \
    f"focusing tiled main window restacked it ABOVE floating VST in X11! stack={stack}"

# Client-side focus redirect (Wine XSetInputFocus main -> VST -> main) syncs layout focus both ways
x11.XSetInputFocus(dpy, w_vst, 1, 0)
drain_events(0.10)
by_title = wait_for_titles(2)
assert by_title["ableton-vst"]["is_focused"], \
    "same-client FocusIn on floating child was dropped instead of syncing layout focus"

x11.XSetInputFocus(dpy, w_main, 1, 0)
drain_events(0.10)
by_title = wait_for_titles(2)
assert by_title["ableton-main"]["is_focused"], \
    "same-client FocusIn back to main window from non-modal VST was blocked"
stack = root_stack_order()
assert stack.index(w_vst) > stack.index(w_main), \
    f"client FocusIn on tiled main window restacked it ABOVE floating VST! stack={stack}"

# 6. Wine/Ableton same-PID Globally Active dialog WITHOUT _NET_WM_STATE_MODAL and WITHOUT client
# XSetInputFocus (Wine ignores WM_TAKE_FOCUS(time=0) once focus_time > 0 and waits for root
# _NET_ACTIVE_WINDOW before updating Win32 foreground): root _NET_ACTIVE_WINDOW MUST immediately
# switch to w_wine_dlg on map and on focus transitions!
w_wine_dlg = x11.XCreateSimpleWindow(dpy, root, 220, 220, 380, 150, 0, 0, 0)
x11.XSelectInput(dpy, w_wine_dlg, StructureNotifyMask | FocusChangeMask)
set_title(w_wine_dlg, "ableton-quit-box")
set_globally_active(w_wine_dlg)
x11.XChangeProperty(dpy, w_wine_dlg, XA_WM_TRANSIENT_FOR, XA_WINDOW, 32, PropModeReplace, parent_arr, 1)
x11.XChangeProperty(dpy, w_wine_dlg, NET_WM_WINDOW_TYPE, XA_ATOM, 32, PropModeReplace, dlg_type, 1)
x11.XMapWindow(dpy, w_wine_dlg)
x11.XSync(dpy, 0)
by_title = wait_for_titles(3)
drain_events(0.10)
assert get_window_prop(root, NET_ACTIVE_WINDOW) == w_wine_dlg, \
    f"root _NET_ACTIVE_WINDOW stayed stuck on main ({hex(get_window_prop(root, NET_ACTIVE_WINDOW))}) instead of dialog ({hex(w_wine_dlg)})"
assert NET_WM_STATE_FOCUSED in get_atom_prop(w_wine_dlg, NET_WM_STATE)
assert NET_WM_STATE_FOCUSED not in get_atom_prop(w_main, NET_WM_STATE)

# Switch focus to main and back via IPC without client calling XSetInputFocus -> _NET_ACTIVE_WINDOW tracks both
ipc({"cmd": "action", "name": "focus-window", "id": by_title["ableton-main"]["id"]})
drain_events(0.08)
assert get_window_prop(root, NET_ACTIVE_WINDOW) == w_main
ipc({"cmd": "action", "name": "focus-window", "id": by_title["ableton-quit-box"]["id"]})
drain_events(0.08)
assert get_window_prop(root, NET_ACTIVE_WINDOW) == w_wine_dlg
x11.XUnmapWindow(dpy, w_wine_dlg)
x11.XDestroyWindow(dpy, w_wine_dlg)
x11.XUnmapWindow(dpy, w_vst)
x11.XDestroyWindow(dpy, w_vst)
drain_events(0.10)
wait_for_titles(1)

# 7. Wine/Ableton WM_GETMINMAXINFO tiled half-width resize loop & storm suppression:
# Map a non-maximized resizable Globally Active window (tiled at default 0.5 width ~630px on 1280x720)
# that clamps width to min_w=1000 via XResizeWindow whenever ConfigureNotify width < 1000 and not maximized.
w_daw = x11.XCreateSimpleWindow(dpy, root, 0, 0, 1100, 650, 0, 0, 0)
x11.XSelectInput(dpy, w_daw, StructureNotifyMask | FocusChangeMask)
set_title(w_daw, "ableton-daw-tiled")
set_globally_active(w_daw)
x11.XMapWindow(dpy, w_daw)
x11.XSync(dpy, 0)
by_title = wait_for_titles(2)
assert not by_title["ableton-daw-tiled"]["is_floating"]

daw_cfgs = []
ev = XEvent()
deadline = time.monotonic() + 0.25
while time.monotonic() < deadline:
    x11.XSync(dpy, 0)
    while x11.XPending(dpy) > 0:
        x11.XNextEvent(dpy, ctypes.byref(ev))
        if ev.type == ConfigureNotify and ev.xconfigure.window == w_daw:
            daw_cfgs.append((ev.xconfigure.width, ev.xconfigure.height))
            st = get_atom_prop(w_daw, NET_WM_STATE)
            if ev.xconfigure.width < 1000 and NET_WM_STATE_MAXIMIZED_VERT not in st:
                x11.XResizeWindow(dpy, w_daw, 1000, max(ev.xconfigure.height, 600))
    time.sleep(0.01)

assert len(daw_cfgs) >= 1 and daw_cfgs[-1][0] >= 1000, \
    f"tiled column did not widen to satisfy client min width 1000: cfgs={daw_cfgs}"
assert len(daw_cfgs) <= 8, f"WM_GETMINMAXINFO clamp caused ConfigureNotify storm: {len(daw_cfgs)} events ({daw_cfgs})"
_, steady_cnt = drain_events(0.10)
assert steady_cnt == 0, f"expected 0 steady-state ConfigureNotify events after widening, got {steady_cnt}"

# Now user manually shrinks the column below 1000px (`user_sized_tiled = true`), and client hammers
# 10 rejected XResizeWindow(1000, 600) requests -> compositor must cap synthetic ConfigureNotify replies!
ipc({"cmd": "action", "name": "set-column-width", "delta": "-50%"})
drain_events(0.08)
for _ in range(10):
    x11.XResizeWindow(dpy, w_daw, 1000, 600)
_, storm_cnt = drain_events(0.12)
assert storm_cnt <= 2, f"repeated rejected ConfigureRequests triggered synthetic ConfigureNotify storm: {storm_cnt}"
PY
    WINE_XW_RC=0
    env -u KAJO_COMP_NO_XWAYLAND -u DISPLAY KAJO_COMP_NO_DBUS_ENV=1 XDG_CONFIG_HOME="$WINE_XW_CFG" \
        timeout 30 "$KC" -q --exit-with-command -- python3 "$RT/wine_xw_test.py" || WINE_XW_RC=1
    check "XWayland Wine/Proton stacking, modal focus redirect, ConfigureRequest & maximize stability" 0 $WINE_XW_RC

    # Regression: XWayland position-only configures must be coalesced during scroll animations
    # and flushed once settled rather than firing per-frame ConfigureNotify storms.
    XW_ANIM_CFG="$RT/xw-anim-cfg"
    mkdir -p "$XW_ANIM_CFG/kajo"
    cat > "$XW_ANIM_CFG/kajo/comp.toml" << 'EOF'
[layout]
default_column_width = 0.75

[animations]
enabled = true

[xwayland]
enabled = true
EOF
    cat > "$RT/xw_anim_test.py" << 'PY'
import ctypes, json, os, socket, time

x11 = ctypes.CDLL("libX11.so.6")
x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
x11.XOpenDisplay.restype = ctypes.c_void_p
x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
x11.XDefaultRootWindow.restype = ctypes.c_ulong
x11.XCreateSimpleWindow.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_int,
    ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_ulong, ctypes.c_ulong,
]
x11.XCreateSimpleWindow.restype = ctypes.c_ulong
x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
x11.XInternAtom.restype = ctypes.c_ulong
x11.XChangeProperty.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_ulong,
    ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_int,
]
x11.XSelectInput.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_long]
x11.XMapWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
x11.XPending.argtypes = [ctypes.c_void_p]
x11.XPending.restype = ctypes.c_int
x11.XNextEvent.argtypes = [ctypes.c_void_p, ctypes.c_void_p]

class XConfigureEvent(ctypes.Structure):
    _fields_ = [
        ("type", ctypes.c_int),
        ("serial", ctypes.c_ulong),
        ("send_event", ctypes.c_int),
        ("display", ctypes.c_void_p),
        ("event", ctypes.c_ulong),
        ("window", ctypes.c_ulong),
        ("x", ctypes.c_int),
        ("y", ctypes.c_int),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("border_width", ctypes.c_int),
        ("above", ctypes.c_ulong),
        ("override_redirect", ctypes.c_int),
    ]

class XEvent(ctypes.Union):
    _fields_ = [
        ("type", ctypes.c_int),
        ("xconfigure", XConfigureEvent),
        ("pad", ctypes.c_long * 24),
    ]

def ipc(payload):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.environ["KAJO_COMP_SOCKET"])
    s.sendall((json.dumps(payload) + "\n").encode())
    out = b""
    while not out.endswith(b"\n"):
        chunk = s.recv(4096)
        if not chunk:
            break
        out += chunk
    s.close()
    return json.loads(out.decode())

dpy = x11.XOpenDisplay(None)
assert dpy, "XOpenDisplay failed"
root = x11.XDefaultRootWindow(dpy)
XA_STRING = 31
XA_WM_NAME = 39
PropModeReplace = 0
StructureNotifyMask = 1 << 17
ConfigureNotify = 22

def set_title(w, title):
    b = title.encode()
    x11.XChangeProperty(dpy, w, XA_WM_NAME, XA_STRING, 8, PropModeReplace, b, len(b))

def collect_cfgs(target_win, duration_s, start_pos=None):
    synth_xs = []
    pos_transitions = []
    total_cfgs = 0
    last_pos = start_pos
    ev = XEvent()
    deadline = time.monotonic() + duration_s
    while True:
        x11.XSync(dpy, 0)
        while x11.XPending(dpy) > 0:
            x11.XNextEvent(dpy, ctypes.byref(ev))
            if ev.type == ConfigureNotify and ev.xconfigure.window == target_win:
                total_cfgs += 1
                c = ev.xconfigure
                pos = (c.x, c.y)
                if c.send_event != 0:
                    synth_xs.append(c.x)
                if pos != last_pos:
                    pos_transitions.append(pos)
                    last_pos = pos
        if time.monotonic() >= deadline:
            break
        time.sleep(0.01)
    return synth_xs, pos_transitions, total_cfgs, last_pos

w1 = x11.XCreateSimpleWindow(dpy, root, 0, 0, 600, 500, 0, 0, 0)
x11.XSelectInput(dpy, w1, StructureNotifyMask)
set_title(w1, "anim-win-1")
x11.XMapWindow(dpy, w1)
w2 = x11.XCreateSimpleWindow(dpy, root, 0, 0, 600, 500, 0, 0, 0)
set_title(w2, "anim-win-2")
x11.XMapWindow(dpy, w2)
x11.XSync(dpy, 0)

for _ in range(150):
    wins = ipc({"cmd": "get-windows"})["ok"]["windows"]
    if len(wins) == 2:
        break
    time.sleep(0.02)
assert len(wins) == 2, f"expected 2 mapped windows, got {wins}"

_, init_pos, _, last_pos = collect_cfgs(w1, 1.0)
assert len(init_pos) >= 1 and last_pos is not None, f"expected initial ConfigureNotify on w1, got {init_pos}"
x_col2_focused = last_pos[0]

# Scroll left to column 1; animation configures must coalesce and flush final settled x.
res = ipc({"cmd": "action", "name": "focus-column-left"})
assert "ok" in res, res
synth_left, pos_left, total_left, last_pos = collect_cfgs(w1, 1.0, last_pos)
assert len(synth_left) == 1, f"expected 1 synthetic ConfigureNotify on scroll left, got {len(synth_left)}: {synth_left}"
assert len(pos_left) == 1, f"expected 1 position transition on scroll left, got {len(pos_left)}: {pos_left}"
assert 1 <= total_left <= 2, f"expected 1-2 total ConfigureNotify on scroll left (no per-frame restack noise), got {total_left}"
assert pos_left[-1][0] != x_col2_focused and synth_left[-1] == pos_left[-1][0], \
    f"unexpected scroll-left coords: synth={synth_left}, pos={pos_left}, prev={x_col2_focused}"

# Scroll back right to column 2; w1 must return cleanly to x_col2_focused with coalesced configures.
res = ipc({"cmd": "action", "name": "focus-column-right"})
assert "ok" in res, res
synth_right, pos_right, total_right, last_pos = collect_cfgs(w1, 1.0, last_pos)
assert len(synth_right) == 1, f"expected 1 synthetic ConfigureNotify on scroll right, got {len(synth_right)}: {synth_right}"
assert len(pos_right) == 1, f"expected 1 position transition on scroll right, got {len(pos_right)}: {pos_right}"
assert 1 <= total_right <= 2, f"expected 1-2 total ConfigureNotify on scroll right (no per-frame restack noise), got {total_right}"
assert pos_right[-1][0] == x_col2_focused and synth_right[-1] == x_col2_focused, \
    f"expected w1 x to return to {x_col2_focused}, got synth={synth_right}, pos={pos_right}"
PY
    XW_ANIM_RC=0
    env -u KAJO_COMP_NO_XWAYLAND -u DISPLAY KAJO_COMP_NO_DBUS_ENV=1 XDG_CONFIG_HOME="$XW_ANIM_CFG" \
        timeout 30 "$KC" -q --exit-with-command -- python3 "$RT/xw_anim_test.py" || XW_ANIM_RC=1
    check "XWayland scroll animations coalesce position ConfigureNotify until settled" 0 $XW_ANIM_RC
fi

# Regression: holding a reload-config keybind past repeat_delay must not UAF s->binds or re-arm repeat
RELOAD_HOLD_CFG="$RT/reload-hold-cfg"
mkdir -p "$RELOAD_HOLD_CFG/kajo"
cat > "$RELOAD_HOLD_CFG/kajo/comp.toml" << 'EOF'
[input.keyboard]
repeat_delay = 50
repeat_rate = 50
EOF
cat > "$RELOAD_HOLD_CFG/kajo/binds.toml" << 'EOF'
[[bind]]
key = "mod+shift+r"
action = "reload-config"
repeat = true
EOF
RELOAD_HOLD_RC=0
XDG_CONFIG_HOME="$RELOAD_HOLD_CFG" timeout 30 "$KC" -q --exit-with-command -- sh -c "
    set -e
    # Hold mod+shift+r (KEY_R = 19) for 200ms (> repeat_delay=50ms) on valid config
    \"$CL\" vkbd-hold mod+shift 19 200
    \"$KC\" msg get-workspaces | grep -q '\"ok\"'

    # Repeat on a broken config to ensure reload-config never arms key repeat
    printf '[[[broken toml\n' > '$RELOAD_HOLD_CFG/kajo/comp.toml'
    \"$CL\" vkbd-hold mod+shift 19 200
    \"$KC\" msg get-workspaces | grep -q '\"ok\"'
" || RELOAD_HOLD_RC=1
check "virtual keyboard hold on reload-config bind past repeat delay (valid + broken config)" 0 $RELOAD_HOLD_RC

# Regression suite (#18 P0-4/P0-5/P0-6, P1-12, P1-36, P2-4):
# - get-lock-state / GetLockState IPC contract
# - ext-session-lock-v1 locked emission with 0 enabled outputs (after power-off-monitors)
# - DPMS-blanked wake on virtual keyboard activity after 250ms debounce
# - vrr_supported field in get-outputs JSON
# - exclusive-keyboard layer surface destroy-without-unmap restores focus
# - IPC HANGUP read-before-close & 0600 socket permissions
# - Shift-only switcher bind confirms on Shift release
HARDEN_CFG="$RT/harden-cfg"
mkdir -p "$HARDEN_CFG/kajo/web"
cat > "$HARDEN_CFG/kajo/comp.toml" << 'EOF'
[animations]
enabled = false
EOF
cat > "$HARDEN_CFG/kajo/binds.toml" << 'EOF'
[[bind]]
key = "shift+tab"
action = "next-window"
EOF
HARDEN_RC=0
cat > "$RT/harden.sh" << 'EOS'
#!/bin/sh
set -e
# 1. Socket permissions must be 0600 and get-outputs exposes vrr_supported
SOCK_MODE=$(stat -c '%a' "$KAJO_COMP_SOCKET")
[ "$SOCK_MODE" = '600' ]
"$KC" msg get-outputs | grep -q '"vrr_supported":'

# 2. Both get-lock-state and GetLockState IPC contracts report unlocked -> locked -> unlocked
python3 - << 'PY'
import os, socket, json
def req(payload):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.environ["KAJO_COMP_SOCKET"])
    s.sendall((json.dumps(payload) + "\n").encode())
    data = s.recv(4096).decode().strip()
    s.close()
    return json.loads(data)
assert req({"cmd": "get-lock-state"}) == {"ok": {"locked": False}}
assert req({"Action": "GetLockState"}) == {"Ok": {"Locked": False}}
PY

"$CL" lock-hold "$RT/lock1.ready" "$RT/lock1.unlock" &
LPID=$!
for _ in $(seq 60); do [ -f "$RT/lock1.ready" ] && break; sleep 0.02; done
[ -f "$RT/lock1.ready" ]
python3 - << 'PY'
import os, socket, json
def req(payload):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.environ["KAJO_COMP_SOCKET"])
    s.sendall((json.dumps(payload) + "\n").encode())
    data = s.recv(4096).decode().strip()
    s.close()
    return json.loads(data)
assert req({"cmd": "get-lock-state"}) == {"ok": {"locked": True}}
assert req({"Action": "GetLockState"}) == {"Ok": {"Locked": True}}
PY
touch "$RT/lock1.unlock"
wait "$LPID"

# 3. Power off monitors, verify lock still emits locked with 0 enabled outputs, then wake via input after 250ms debounce
"$KC" msg action power-off-monitors | grep -q '"ok"'
"$KC" msg get-outputs | grep -q '"active":false'
"$CL" lock-hold "$RT/lock2.ready" "$RT/lock2.unlock" &
LPID2=$!
for _ in $(seq 60); do [ -f "$RT/lock2.ready" ] && break; sleep 0.02; done
[ -f "$RT/lock2.ready" ]
touch "$RT/lock2.unlock"
wait "$LPID2"

sleep 0.30
"$CL" vkbd-hold '' 30 20
"$KC" msg get-outputs | grep -q '"active":true'

# 4. Exclusive-keyboard layer surface destroyed without unmap restores keyboard focus
"$CL" layer-excl-destroy

# 5. Fire-and-forget IPC write + immediate close (READABLE|HANGUP) must still execute action
python3 - << 'PY'
import os, socket
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(os.environ["KAJO_COMP_SOCKET"])
s.sendall(b'{"cmd":"action","name":"set-output-brightness","brightness":0.75}\n')
s.close()
PY
for _ in $(seq 40); do
    if "$KC" msg get-outputs | grep -q '"hdr_brightness":0.750'; then break; fi
    sleep 0.02
done
"$KC" msg get-outputs | grep -q '"hdr_brightness":0.750'
"$KC" msg action set-output-brightness brightness=1.0 | grep -q '"ok"'

# 6. Unrelated subdir edit under ~/.config/kajo/web/ must not disrupt compositor
printf 'unrelated = true\n' > "$HARDEN_CFG/kajo/web/test.toml"
sleep 0.08
"$KC" msg get-workspaces | grep -q '"ok"'

# 7. Shift-only switcher bind (shift+tab, KEY_TAB=15) confirms on Shift release
"$CL" hold 2 "$RT/sw-shift.ready" &
SWPID=$!
for _ in $(seq 50); do [ -f "$RT/sw-shift.ready" ] && break; sleep 0.02; done
[ -f "$RT/sw-shift.ready" ]
BEFORE_WINS=$("$KC" msg get-windows)
"$CL" vkbd-hold shift 15 40
AFTER_WINS=$("$KC" msg get-windows)
[ "$BEFORE_WINS" != "$AFTER_WINS" ]
rm -f "$RT/sw-shift.ready"
wait "$SWPID" || true
EOS
chmod +x "$RT/harden.sh"
KC="$KC" CL="$CL" RT="$RT" HARDEN_CFG="$HARDEN_CFG" XDG_CONFIG_HOME="$HARDEN_CFG" \
    timeout 30 "$KC" -q --exit-with-command -- "$RT/harden.sh" || HARDEN_RC=1
check "hardening regressions: GetLockState, 0-output lock, DPMS wake, vrr_supported, excl-layer focus, IPC HANGUP, Shift switcher" 0 $HARDEN_RC

exit $fail
