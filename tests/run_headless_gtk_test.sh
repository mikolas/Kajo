#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -lt 2 ]; then
    echo "usage: $0 <kajo-comp-bin> <test-bin> [args...]" >&2
    exit 2
fi

KC="$1"
shift

TMP_DIR=$(mktemp -d "${TMPDIR:-/tmp}/kajo-gtk-test.XXXXXX")
cleanup() {
    rm -rf "$TMP_DIR"
}
trap cleanup EXIT

mkdir -p "$TMP_DIR/cfg/kajo" "$TMP_DIR/state"
cat >"$TMP_DIR/cfg/kajo/comp.toml" <<'EOF'
[animations]
enabled = false

[xwayland]
enabled = false
EOF

set +e
env \
    -u WAYLAND_DISPLAY \
    -u DISPLAY \
    -u KAJO_COMP_SOCKET \
    -u DBUS_SESSION_BUS_ADDRESS \
    XDG_RUNTIME_DIR="$TMP_DIR" \
    XDG_CONFIG_HOME="$TMP_DIR/cfg" \
    XDG_STATE_HOME="$TMP_DIR/state" \
    GSK_RENDERER=cairo \
    GTK_A11Y=none \
    GDK_DEBUG=no-portals \
    GIO_USE_VFS=local \
    GSETTINGS_BACKEND=memory \
    WLR_BACKENDS=headless \
    WLR_RENDERER=pixman \
    WLR_LIBINPUT_NO_DEVICES=1 \
    KAJO_COMP_NO_XWAYLAND=1 \
    KAJO_COMP_NO_DBUS_ENV=1 \
    "$KC" -q --exit-with-command -- "$@"
rc=$?
set -e
exit "$rc"
