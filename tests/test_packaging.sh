#!/usr/bin/env bash
# Packaging checks for the desktop icon and notifications identity:
#   - `cmake --install` stages the default icon and an Icon=popterm entry.
#   - build-deb.sh produces the same entry/icon with the checked-in asset.
#   - a source tree without an icon asset still builds a working deb whose
#     desktop entry has no Icon key.
set -eu

if [ "$#" -ne 4 ]; then
    echo "usage: $0 SOURCE_DIR BUILD_DIR POPTERM_BIN CMAKE" >&2
    exit 2
fi

SOURCE_DIR=$1
BUILD_DIR=$2
POPTERM_BIN=$3
CMAKE=$4

if [ "$(uname -s)" != "Linux" ] || ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "skipped: Linux and dpkg-deb are required"
    exit 77
fi

fail() {
    echo "test_packaging: $*" >&2
    exit 1
}

unset POPTERM_ICON

WORK=$(mktemp -d "${TMPDIR:-/tmp}/popterm-packaging-test.XXXXXX")
cleanup() {
    rm -rf "$WORK"
}
trap cleanup EXIT HUP INT TERM

# 1. CMake install: icon staged under hicolor and desktop entry references it.
"$CMAKE" --install "$BUILD_DIR" --prefix "$WORK/install" >/dev/null
[ -x "$WORK/install/bin/popterm" ] || fail "cmake install did not stage the binary"
[ -f "$WORK/install/share/icons/hicolor/256x256/apps/popterm.png" ] ||
    fail "cmake install did not stage the default icon"
grep -qx 'Icon=popterm' "$WORK/install/share/applications/popterm.desktop" ||
    fail "cmake install desktop entry lacks Icon=popterm"

# 2. build-deb.sh on a minimal tree: without an icon asset the desktop entry
#    has no Icon key; adding the default asset installs both icon and key.
REPO="$WORK/repo"
mkdir -p "$REPO/packaging/linux" "$REPO/examples" "$REPO/build"
cp "$SOURCE_DIR/packaging/linux/build-deb.sh" "$REPO/packaging/linux/"
cp "$SOURCE_DIR/packaging/linux/popterm.desktop" "$REPO/packaging/linux/"
cp "$SOURCE_DIR/packaging/linux/popterm.service" "$REPO/packaging/linux/"
cp "$SOURCE_DIR/README.md" "$REPO/"
cp "$SOURCE_DIR/examples/config.toml" "$REPO/examples/"
cp "$POPTERM_BIN" "$REPO/build/popterm"
chmod 0755 "$REPO/build/popterm"

DEB="$REPO/dist/popterm_0.0.0_amd64.deb"
LOG="$WORK/build-deb.log"

build_deb() {
    rm -rf "$REPO/dist"
    bash "$REPO/packaging/linux/build-deb.sh" --no-build \
        --build-dir "$REPO/build" --output-dir "$REPO/dist" \
        --version 0.0.0 --arch amd64 >"$LOG" 2>&1 ||
        {
            cat "$LOG" >&2
            fail "build-deb.sh failed"
        }
    [ -f "$DEB" ] || fail "build-deb.sh did not produce $DEB"
}

build_deb
grep -q "no icon found" "$LOG" ||
    fail "missing-icon build did not report the fallback"
mkdir -p "$WORK/without"
dpkg-deb -x "$DEB" "$WORK/without"
[ ! -e "$WORK/without/usr/share/icons/hicolor/256x256/apps/popterm.png" ] ||
    fail "missing-icon package unexpectedly installed an icon"
if grep -q '^Icon=' "$WORK/without/usr/share/applications/popterm.desktop"; then
    fail "missing-icon package wrote an Icon key"
fi

DEFAULT_ICON="$SOURCE_DIR/packaging/linux/popterm.png"
[ -f "$DEFAULT_ICON" ] || fail "default icon asset is missing from the source tree"
cp "$DEFAULT_ICON" "$REPO/packaging/linux/"
build_deb
mkdir -p "$WORK/with"
dpkg-deb -x "$DEB" "$WORK/with"
cmp "$DEFAULT_ICON" \
    "$WORK/with/usr/share/icons/hicolor/256x256/apps/popterm.png"
grep -qx 'Icon=popterm' "$WORK/with/usr/share/applications/popterm.desktop" ||
    fail "package desktop entry lacks Icon=popterm"

echo "packaging checks passed"
