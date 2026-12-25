#!/usr/bin/env bash
# Build a Debian .deb for popterm from this source tree.
#
# Usage:
#   packaging/linux/build-deb.sh [options]
#
# Options:
#   --build-dir DIR    CMake build directory (default: <repo>/build)
#   --no-build         use an existing build directory as-is
#   --output-dir DIR   where to write the .deb (default: <repo>/dist)
#   --version VERSION  package version (default: project(VERSION) in CMakeLists.txt)
#   --arch ARCH        Debian architecture (default: dpkg --print-architecture)
#   -h, --help         show this help
#
# Environment:
#   POPTERM_DEB_MAINTAINER  Maintainer field (default is a placeholder; set it
#                           for anything you actually distribute).
#   POPTERM_DEB_DEPENDS     Override the Depends field.
#   POPTERM_DEB_RECOMMENDS  Override the Recommends field.
#   POPTERM_ICON            Path to a PNG or SVG icon to install as popterm.png
#                           / popterm.svg. Without it, packaging/linux/popterm.*
#                           (the checked-in default is popterm.png) and
#                           assets/popterm.* are tried; if nothing exists the
#                           desktop file ships without an Icon key.
#
# The script stages a package root and calls `dpkg-deb --build
# --root-owner-group`; it does not run fakeroot. Build it on the oldest Debian
# release you want to support (the binary links the host's libstdc++/glibc).
#
# Depends is best-effort: SDL3 is missing from Debian 12 and Ubuntu 22.04, so a
# dynamically linked build needs a backport (or ship a statically linked SDL3).
# libfmt9 is the fmt 9 runtime package (Debian 12 / Ubuntu 24.04); newer
# distributions use a different runtime package name. Override
# POPTERM_DEB_DEPENDS when your distribution uses different package names. libx11-6 is only needed when
# the build links X11.
#
# An apt repository is intentionally not managed here; see the reprepro/aptly
# sketch in README.md ("Packaging / 打包").

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)

BUILD_DIR="$REPO_ROOT/build"
OUTPUT_DIR="$REPO_ROOT/dist"
VERSION=""
ARCH=""
DO_BUILD=1

usage() {
    cat <<'EOF'
Build a Debian .deb for popterm.

Usage:
  packaging/linux/build-deb.sh [options]

Options:
  --build-dir DIR    CMake build directory (default: <repo>/build)
  --no-build         use an existing build directory as-is
  --output-dir DIR   where to write the .deb (default: <repo>/dist)
  --version VERSION  package version (default: project(VERSION))
  --arch ARCH        Debian architecture (default: dpkg --print-architecture)
  -h, --help         show this help

Environment:
  POPTERM_DEB_MAINTAINER  Maintainer field (placeholder by default)
  POPTERM_DEB_DEPENDS     Override Depends
  POPTERM_DEB_RECOMMENDS  Override Recommends
  POPTERM_ICON            PNG or SVG icon to install
EOF
}

die() {
    printf 'popterm build-deb: error: %s\n' "$*" >&2
    exit 1
}

note() {
    printf 'popterm build-deb: %s\n' "$*"
}

absolute_path() {
    case "$1" in
        /*) printf '%s\n' "$1" ;;
        *) printf '%s/%s\n' "$(pwd)" "$1" ;;
    esac
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --build-dir)
            [ "$#" -ge 2 ] || die "--build-dir requires a directory"
            BUILD_DIR=$(absolute_path "$2")
            shift 2
            ;;
        --no-build)
            DO_BUILD=0
            shift
            ;;
        --output-dir)
            [ "$#" -ge 2 ] || die "--output-dir requires a directory"
            OUTPUT_DIR=$(absolute_path "$2")
            shift 2
            ;;
        --version)
            [ "$#" -ge 2 ] || die "--version requires a value"
            VERSION=$2
            shift 2
            ;;
        --arch)
            [ "$#" -ge 2 ] || die "--arch requires a value"
            ARCH=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown option '$1' (try --help)"
            ;;
    esac
done

[ "$(uname -s)" = "Linux" ] || die \
    "this script builds a Linux .deb and must run on Linux (dpkg is required)"
command -v dpkg-deb >/dev/null 2>&1 || die \
    "dpkg-deb not found; install dpkg (Debian/Ubuntu: apt install dpkg) or run this in a Debian container"
if [ "$DO_BUILD" -eq 1 ]; then
    command -v cmake >/dev/null 2>&1 || die "cmake not found"
fi

if [ -z "$VERSION" ]; then
    VERSION=$(sed -n \
        's/^[[:space:]]*project([[:space:]]*popterm[[:space:]][[:space:]]*VERSION[[:space:]][[:space:]]*\([0-9][0-9A-Za-z.+_-]*\).*/\1/p' \
        "$REPO_ROOT/CMakeLists.txt" | head -n 1)
    [ -n "$VERSION" ] || die "could not parse project(VERSION) from CMakeLists.txt"
fi
case "$VERSION" in
    *[!0-9A-Za-z.+_~-]*) die "invalid version '$VERSION'" ;;
esac

if [ -z "$ARCH" ]; then
    if command -v dpkg >/dev/null 2>&1; then
        ARCH=$(dpkg --print-architecture)
    else
        case "$(uname -m)" in
            x86_64|amd64) ARCH=amd64 ;;
            aarch64|arm64) ARCH=arm64 ;;
            armv7l|armv7*) ARCH=armhf ;;
            i386|i486|i586|i686) ARCH=i386 ;;
            *) die "cannot map '$(uname -m)' to a Debian architecture; pass --arch" ;;
        esac
    fi
fi
case "$ARCH" in
    *[!a-z0-9-]*) die "invalid Debian architecture '$ARCH'" ;;
esac

if [ "$DO_BUILD" -eq 1 ]; then
    if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
        command -v ninja >/dev/null 2>&1 || die "ninja not found (required to configure the build)"
        note "configuring $BUILD_DIR (Release)"
        cmake -S "$REPO_ROOT" -B "$BUILD_DIR" -G Ninja \
            -DCMAKE_BUILD_TYPE=Release
    fi
    note "building popterm in $BUILD_DIR"
    cmake --build "$BUILD_DIR" --target popterm
fi

APP_BIN="$BUILD_DIR/popterm"
[ -x "$APP_BIN" ] || die "binary not found: $APP_BIN (build first, or drop --no-build)"

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/popterm-deb.XXXXXX")
cleanup() {
    rm -rf "$STAGE"
}
trap cleanup EXIT HUP INT TERM

ROOT="$STAGE/root"
mkdir -p \
    "$ROOT/DEBIAN" \
    "$ROOT/usr/bin" \
    "$ROOT/usr/share/applications" \
    "$ROOT/usr/lib/systemd/user" \
    "$ROOT/usr/share/doc/popterm/examples"

install -m 0755 "$APP_BIN" "$ROOT/usr/bin/popterm"
install -m 0644 "$REPO_ROOT/packaging/linux/popterm.service" \
    "$ROOT/usr/lib/systemd/user/popterm.service"
install -m 0644 "$REPO_ROOT/README.md" "$ROOT/usr/share/doc/popterm/README.md"
install -m 0644 "$REPO_ROOT/examples/config.toml" \
    "$ROOT/usr/share/doc/popterm/examples/config.toml"
for extra in LICENSE COPYING; do
    if [ -f "$REPO_ROOT/$extra" ]; then
        install -m 0644 "$REPO_ROOT/$extra" "$ROOT/usr/share/doc/popterm/$extra"
    fi
done

ICON_PATH="${POPTERM_ICON:-}"
if [ -z "$ICON_PATH" ]; then
    for candidate in \
        "$REPO_ROOT/packaging/linux/popterm.png" \
        "$REPO_ROOT/packaging/linux/popterm.svg" \
        "$REPO_ROOT/assets/popterm.png" \
        "$REPO_ROOT/assets/popterm.svg"; do
        if [ -f "$candidate" ]; then
            ICON_PATH=$candidate
            break
        fi
    done
fi
if [ -n "$ICON_PATH" ]; then
    case "$ICON_PATH" in
        *.png)
            ICON_DIR="$ROOT/usr/share/icons/hicolor/256x256/apps"
            ICON_NAME=popterm.png
            ;;
        *.svg)
            ICON_DIR="$ROOT/usr/share/icons/hicolor/scalable/apps"
            ICON_NAME=popterm.svg
            ;;
        *)
            die "unsupported icon '$ICON_PATH' (expected .png or .svg)"
            ;;
    esac
    [ -f "$ICON_PATH" ] || die "icon not found: $ICON_PATH"
    mkdir -p "$ICON_DIR"
    install -m 0644 "$ICON_PATH" "$ICON_DIR/$ICON_NAME"
    note "installing icon: $ICON_PATH"
else
    note "no icon found (packaging/linux/popterm.png or .svg); desktop entry will have no Icon key"
fi

DESKTOP="$ROOT/usr/share/applications/popterm.desktop"
cat "$REPO_ROOT/packaging/linux/popterm.desktop" > "$DESKTOP"
if [ -n "$ICON_PATH" ]; then
    # The source file has a single [Desktop Entry] group, so appending here
    # stays inside it.
    printf 'Icon=popterm\n' >> "$DESKTOP"
fi
chmod 0644 "$DESKTOP"

MAINTAINER="${POPTERM_DEB_MAINTAINER:-popterm maintainers <dev@popterm.invalid>}"
DEPENDS="${POPTERM_DEB_DEPENDS:-libc6 (>= 2.34), libstdc++6 (>= 12), libfmt9 (>= 9.1), libfreetype6 (>= 2.11), libfontconfig1, libsdl3-0 (>= 3.4), libcurl4, libx11-6, libwayland-client0}"
RECOMMENDS="${POPTERM_DEB_RECOMMENDS:-fonts-dejavu-core, fonts-noto-color-emoji}"
INSTALLED_SIZE=$(du -sk "$ROOT" | cut -f 1)

cat > "$ROOT/DEBIAN/control" <<EOF
Package: popterm
Version: $VERSION
Section: x11
Priority: optional
Architecture: $ARCH
Maintainer: $MAINTAINER
Installed-Size: $INSTALLED_SIZE
Depends: $DEPENDS
Recommends: $RECOMMENDS
Description: lightweight hotkey-driven pop-up terminal
 popterm is a resident terminal that appears at a global hotkey or through
 a desktop shortcut. It provides tabs, scrollback, truecolour, themes, IME
 input and a settings panel.
EOF
chmod 0644 "$ROOT/DEBIAN/control"

mkdir -p "$OUTPUT_DIR"
DEB="$OUTPUT_DIR/popterm_${VERSION}_${ARCH}.deb"
rm -f "$DEB"

note "building $DEB"
dpkg-deb --build --root-owner-group "$ROOT" "$DEB"

note "package metadata"
dpkg-deb --field "$DEB" Package Version Architecture Depends
note "package contents"
dpkg-deb --contents "$DEB"

SIZE=$(du -h "$DEB" | cut -f 1)
note "artifact: $DEB ($SIZE)"
