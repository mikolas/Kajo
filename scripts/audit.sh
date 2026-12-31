#!/usr/bin/env bash
# Repeatable static checks for bad practices that the normal build does not flag.
# Read-only: builds go to /tmp, nothing in the working tree is changed.
#
#   scripts/audit.sh warnings   extra compiler warnings (-Wshadow, -Wformat=2, ...)
#   scripts/audit.sh tidy       clang-tidy / clang static analyzer over src/ and tests/
#   scripts/audit.sh sizes      longest functions and files (split candidates)
#   scripts/audit.sh dups       duplicated 8-line windows grouped by file pair
#   scripts/audit.sh blocking   synchronous subprocess / D-Bus calls (UI-thread risks)
#   scripts/audit.sh lifetimes  async calls that pass a raw pointer with no cancellable
#   scripts/audit.sh colors     raw hex colours in style.css that should be tokens
#   scripts/audit.sh design     design-system manifest/GResource parity, radius invariant & drift report
#   scripts/audit.sh comp       kajo-comp rules (spec §7.2/§7.3): no assert/abort/blocking calls in
#                               src/comp, no wlroots/Vulkan/GLib in src/comp/core. Exits 1 on violation.
#   scripts/audit.sh all
#
# Memory/UB bugs are found at runtime instead: scripts/asan-test.sh
set -euo pipefail

src_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$src_dir"

cmd_warnings() {
    local b=/tmp/kajo-audit-warn
    rm -rf "$b"
    CFLAGS="-Wshadow -Wformat=2 -Wnull-dereference -Wduplicated-cond -Wlogical-op -Wcast-qual -Wstrict-prototypes" \
        meson setup "$b" "$src_dir" >/dev/null
    echo "== extra warnings by flag (system headers and generated protocol code excluded)"
    ninja -C "$b" 2>&1 | grep -E "warning:" | grep -v "^/usr/" | grep -v "protocol" \
        | sed -E 's/.*\[(-W[^]]+)\].*/\1/' | sort | uniq -c | sort -rn
    echo "== top files"
    ninja -C "$b" -t clean >/dev/null; ninja -C "$b" 2>&1 | grep -E "warning:" | grep -v "/usr/" \
        | sed -E 's#^(\.\./)*##; s#:[0-9]+:[0-9]+:.*##' | sort | uniq -c | sort -rn | head -10
    rm -rf "$b"
}

cmd_tidy() {
    command -v clang-tidy >/dev/null || { echo "clang-tidy not installed" >&2; exit 1; }
    local b=/tmp/kajo-audit-clang
    rm -rf "$b"
    CC=clang meson setup "$b" "$src_dir" >/dev/null
    ninja -C "$b" >/dev/null 2>&1 || true   # generates protocol headers / resources
    echo "== clang-analyzer findings (insecureAPI noise from glib headers disabled)"
    local out
    out="$(find src tests -name '*.c' ! -path '*vendor*' -print0 \
        | xargs -0 -P "$(nproc)" -n 1 clang-tidy -p "$b" --quiet \
            --checks='-*,clang-analyzer-*,-clang-analyzer-security.insecureAPI.*,-clang-analyzer-optin.performance.Padding,bugprone-sizeof-expression,bugprone-suspicious-string-compare,bugprone-not-null-terminated-result' \
            2>/dev/null | grep -E "warning:" | grep -v "^/usr/" | sed 's#\.\./\.\./.*/Kajo/##' | sort -u || true)"
    if [ -n "$out" ]; then
        echo "$out"
        echo "-- $(echo "$out" | wc -l) finding(s). Known false positives: g_autofree not modelled (leak), flag-enum casts"
        echo "   (EnumCastOutOfRange), sizeof(*ptr) in g_new0. Confirm each by reading the code before changing it."
    else
        echo "clean"
    fi
    rm -rf "$b"
}

cmd_sizes() {
    python3 - <<'EOF'
import glob, re
funcs = []
src_files = sorted(glob.glob('src/**/*.c', recursive=True) + glob.glob('src/**/*.cc', recursive=True))
for f in src_files:
    if 'vendor' in f: continue
    L = open(f).read().split('\n'); i = 0
    while i < len(L):
        line = L[i]
        if re.match(r'^[A-Za-z_][\w\s\*:<>~&]*\(', line) and not line.rstrip().endswith(';') \
           and not line.startswith(('typedef', 'return', 'if', 'else', 'static const', 'const ', 'namespace', 'class ', 'struct ')):
            k, ok = i, False
            while k < len(L) and k < i + 15:
                if L[k].rstrip().endswith(';') and '{' not in L[k]: break
                if '{' in L[k]: ok = True; break
                k += 1
            if ok:
                m = re.findall(r'([A-Za-z_~][\w:]*)\s*\(', line)
                name = m[0] if m else '<anon>'
                e = k
                while e < len(L) and not L[e].startswith('}'): e += 1
                funcs.append((e - i + 1, f, name)); i = e + 1; continue
        i += 1
funcs.sort(reverse=True)
print("== longest functions (heuristic; > 150 lines are split candidates)")
for n, f, name in funcs[:15]: print(f"{n:5d}  {f}:{name}")
print(f"functions > 100 lines: {sum(1 for x in funcs if x[0] > 100)}, > 300: {sum(1 for x in funcs if x[0] > 300)}")
all_files = glob.glob('src/**/*.[ch]', recursive=True) + glob.glob('src/**/*.cc', recursive=True)
files = sorted(((sum(1 for _ in open(f)), f) for f in all_files
                if 'vendor' not in f and 'emoji_dataset' not in f), reverse=True)
print("== largest files (> 1500 lines are split candidates)")
for n, f in files[:15]: print(f"{n:5d}  {f}")
EOF
}

cmd_dups() {
    python3 - <<'EOF'
import glob, re, hashlib, collections
W = 8
idx = collections.defaultdict(list)
src_files = sorted(glob.glob('src/**/*.c', recursive=True) + glob.glob('src/**/*.cc', recursive=True))
for f in src_files:
    if 'vendor' in f: continue
    norm = []
    for n, l in enumerate(open(f).read().split('\n')):
        s = re.sub(r'\s+', ' ', l.strip())
        if not s or s in ('{', '}', '};', '});') or s.startswith(('//', '/*', '*', '#include')): continue
        norm.append((n + 1, s))
    for i in range(len(norm) - W + 1):
        h = hashlib.md5('\n'.join(x[1] for x in norm[i:i + W]).encode()).hexdigest()
        idx[h].append((f, norm[i][0]))
pairs = collections.Counter()
for locs in idx.values():
    if len(locs) < 2: continue
    fs = sorted(set(l[0] for l in locs))
    pairs[tuple(fs) if len(fs) > 1 else (fs[0] + ' (self)',)] += 1
print(f"== duplicated {W}-line windows: {sum(1 for l in idx.values() if len(l) > 1)}")
for k, v in pairs.most_common(15): print(f"{v:4d}  {' | '.join(k)}")
EOF
}

cmd_blocking() {
    echo "== synchronous calls that block the GTK main loop (count per file)"
    grep -rnoE "g_dbus_(connection|proxy)_call_sync|g_dbus_proxy_new_for_bus_sync|g_bus_get_sync|g_spawn_sync|g_spawn_command_line_sync|g_subprocess_communicate(_utf8)?\b[^_]|system *\(|popen *\(" src \
        | awk -F: '{print $1}' | sort | uniq -c | sort -rn
}

cmd_lifetimes() {
    python3 - <<'EOF'
import re, glob
pat = re.compile(r'\b(g_dbus_proxy_call|g_dbus_connection_call|g_file_\w+_async|g_mount_\w+_with_operation|g_volume_mount|gtk_file_dialog_\w+)\s*\(')
print("== async calls with a NULL cancellable and a raw user_data (use-after-free risk if the owner can die first)")
for f in sorted(glob.glob('src/**/*.c', recursive=True) + glob.glob('src/**/*.cc', recursive=True)):
    s = open(f).read()
    for m in pat.finditer(s):
        i, d = m.end(), 1
        while i < len(s) and d:
            d += (s[i] == '(') - (s[i] == ')'); i += 1
        parts, cur, dep = [], '', 0
        for c in s[m.end():i - 1]:
            if c in '([{': dep += 1
            if c in ')]}': dep -= 1
            if c == ',' and dep == 0: parts.append(cur.strip()); cur = ''
            else: cur += c
        parts.append(cur.strip())
        if len(parts) >= 3 and parts[-3] == 'NULL' and 'NULL' not in parts[-2] and not re.search(r'weak|g_object_ref|ctx|job', parts[-1]):
            print(f"{f}:{s[:m.start()].count(chr(10)) + 1}: {m.group(1)} ud={' '.join(parts[-1].split())}")
EOF
}

cmd_colors() {
    echo "== raw hex colours in data/defaults/style.css & styles/*.css (token roles: @metro-*; fold repeats into tokens)"
    grep -hv '^@define-color' data/defaults/style.css data/defaults/styles/*.css \
        | grep -oiE '#[0-9a-f]{6}\b' | tr 'A-F' 'a-f' \
        | sort | uniq -c | sort -rn | head -20
}

cmd_comp() {
    local bad=0
    echo "== kajo-comp: forbidden calls in src/comp (spec §7.2.1, §7.2.3)"
    # waitpid is only allowed with WNOHANG; sleeps and synchronous subprocess helpers never
    if grep -rnE "\b(assert|abort|g_error|g_spawn_sync|g_spawn_command_line_sync|system|popen|sleep|usleep|nanosleep)[[:space:]]*\(" \
            src/comp --include='*.c' --include='*.h'; then bad=1; fi
    if grep -rnE "\bwaitpid[[:space:]]*\(" src/comp --include='*.c' | grep -v WNOHANG; then bad=1; fi
    echo "== kajo-comp: src/comp/core must not include wlroots, Vulkan or GLib (spec §7.2.4)"
    if grep -rnE "#include[[:space:]]*<(wlr/|vulkan/|glib|gio/|wayland-)" src/comp/core; then bad=1; fi
    echo "== kajo-comp: wlr_kfx_* and WLR_HAS_KFX restricted to src/comp/fx/ (spec §15 CB1, CB2)"
    if rg -n "wlr_kfx_|WLR_HAS_KFX" src/comp --glob '!src/comp/fx/**'; then bad=1; fi
    [ "$bad" = 0 ] && echo "ok"
    return "$bad"
}

cmd_design() {
    python3 - <<'EOF'
import pathlib, re, sys

bad = 0
print("== 1. Manifest vs GResource parity (style.css vs resources.gresource.xml)")
style_txt = pathlib.Path("data/defaults/style.css").read_text()
gres_txt = pathlib.Path("data/resources.gresource.xml").read_text()
imports = re.findall(r'@import\s+url\("([^"]+)"\)', style_txt)
missing = [p for p in imports if f"defaults/{p}" not in gres_txt]
if missing:
    for p in missing:
        print(f"FAIL: missing from data/resources.gresource.xml: defaults/{p}")
    bad = 1
else:
    print(f"ok ({len(imports)} imported stylesheets registered)")

print("== 2. Zero-radius invariant (border-radius != 0px outside .osk-key)")
css_files = sorted(pathlib.Path("data/defaults/styles").glob("*.css"))
rad_bad = []
for f in css_files:
    lines = f.read_text().splitlines()
    for idx, line in enumerate(lines, 1):
        m = re.search(r'border-radius:\s*([^;]+);', line)
        if not m:
            continue
        val = m.group(1).strip()
        if val in ("0px", "0"):
            continue
        ctx = "\n".join(lines[max(0, idx - 6):idx])
        if ".osk-key" in ctx and val == "3px":
            continue
        rad_bad.append(f"{f}:{idx}: border-radius: {val}")
if rad_bad:
    for item in rad_bad:
        print(f"FAIL: {item}")
    bad = 1
else:
    print("ok (all rules 0px except .osk-key 3px)")

print("== 3. Token, Cross-Engine, Chrome & Shortcut Conformance")
hex_bad = []
for f in css_files:
    if f.name == "00-tokens.css":
        continue
    cnt = sum(
        len(re.findall(r'#[0-9a-fA-F]{3,8}\b', ln))
        for ln in f.read_text().splitlines()
        if not ln.lstrip().startswith("@define-color")
    )
    if cnt:
        hex_bad.append(f"{f}: {cnt} raw hex literal(s)")
if hex_bad:
    for item in hex_bad:
        print(f"FAIL: {item}")
    bad = 1
else:
    print("ok (0 raw hex literals outside 00-tokens.css)")

tok_txt = pathlib.Path("data/defaults/styles/00-tokens.css").read_text()
gtk_tokens = dict(re.findall(r'@define-color\s+([\w-]+)\s+(#[0-9a-fA-F]{6})\s*;', tok_txt))
cef_txt = pathlib.Path("src/web_cef/cef_chrome_state.cc").read_text()
cef_tokens = dict(re.findall(r'--([\w-]+):\s*(#[0-9a-fA-F]{6})\s*;', cef_txt))
diffs = []
for k in sorted(set(gtk_tokens) & set(cef_tokens)):
    if gtk_tokens[k].lower() != cef_tokens[k].lower():
        diffs.append(f"  {k}: GTK={gtk_tokens[k]} vs web_cef={cef_tokens[k]}")
if diffs:
    print(f"FAIL: kajo-web token divergences vs 00-tokens.css ({len(diffs)}):")
    for d in diffs:
        print(d)
    bad = 1
else:
    print("ok (0 kajo-web token divergences vs 00-tokens.css)")

ov_bad = []
for f in css_files:
    txt = f.read_text()
    btop3 = len(re.findall(r'border-top:\s*3px', txt))
    close_ov = len(re.findall(r'\.settings-close-btn', txt)) if f.name != "30-settings.css" else 0
    if btop3 or close_ov:
        ov_bad.append(f"{f.name}: border-top-3px={btop3}, close-btn-override={close_ov}")
if ov_bad:
    for item in ov_bad:
        print(f"FAIL: deprecated override in {item}")
    bad = 1
else:
    print("ok (0 deprecated border-top-3px or close-btn overrides)")

apps = {
    "files":    "src/files/files_window_keys.c",
    "settings": "src/settings/settings_window.c",
    "viewer":   "src/viewer/viewer_window.c",
    "player":   "src/player/player_window.c",
    "mod":      "src/mod/mod_window.c",
    "ide":      "src/ide/ide_window.c",
    "amiga":    "src/amiga/amiga_window.c",
    "monitor":  "src/monitor/monitor_window.c",
}
print("app global shortcut conformance (Ctrl+Q / Ctrl+F / Ctrl+B):")
for app, path in apps.items():
    p = pathlib.Path(path)
    t = p.read_text() if p.exists() else ""
    has_q = "GDK_KEY_q" in t or "GDK_KEY_Q" in t
    has_f = "GDK_KEY_f" in t or "GDK_KEY_F" in t
    has_b = "GDK_KEY_b" in t or "GDK_KEY_B" in t
    status = "ok" if (has_q and has_f and has_b) else "FAIL"
    print(f"  {app:8s}: [{status}] Ctrl+Q={'yes' if has_q else 'NO ':3s}  Ctrl+F={'yes' if has_f else 'NO ':3s}  Ctrl+B={'yes' if has_b else 'NO ':3s}")
    if status != "ok":
        bad = 1

sys.exit(bad)
EOF
}

case "${1:-all}" in
    warnings)  cmd_warnings ;;
    tidy)      cmd_tidy ;;
    sizes)     cmd_sizes ;;
    dups)      cmd_dups ;;
    blocking)  cmd_blocking ;;
    lifetimes) cmd_lifetimes ;;
    colors)    cmd_colors ;;
    design)    cmd_design ;;
    comp)      cmd_comp ;;
    all)       cmd_sizes; cmd_dups; cmd_blocking; cmd_lifetimes; cmd_colors; cmd_design; cmd_comp; cmd_warnings; cmd_tidy ;;
    *) sed -n '2,17p' "$0"; exit 2 ;;
esac
