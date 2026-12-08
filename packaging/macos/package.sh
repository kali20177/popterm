#!/usr/bin/env bash
# Build a distributable popterm .dmg.
#
# Usage:
#   packaging/macos/package.sh [options]
#
# Options:
#   --build-dir DIR    CMake build directory (default: <repo>/build)
#   --no-build         use an existing build directory as-is
#   --no-bundle        keep Homebrew library paths (skip dylibbundler)
#   --output-dir DIR   where to write the .dmg (default: <repo>/dist)
#   --version VERSION  artifact version (default: project(VERSION) in CMakeLists.txt)
#   --arch ARCH        artifact architecture label (default: binary arch / universal)
#   -h, --help         show this help
#
# Environment:
#   POPTERM_CODESIGN_IDENTITY
#       "Developer ID Application: ..." identity. Unset or "-" means an ad-hoc
#       signature (runs on this Mac, rejected by Gatekeeper elsewhere).
#   POPTERM_NOTARY_PROFILE
#       A `notarytool` keychain profile created with
#       `xcrun notarytool store-credentials <profile>`. When set, the dmg is
#       submitted for notarization, stapled, and assessed with spctl.
#       Requires POPTERM_CODESIGN_IDENTITY; the script itself never handles
#       credentials or team IDs.
#
# The dmg contains popterm.app plus an /Applications symlink. Builds are
# signed after copying into the staging tree, so the build directory keeps the
# original artifact and can be reused for other targets.

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)

BUILD_DIR="$REPO_ROOT/build"
OUTPUT_DIR="$REPO_ROOT/dist"
VERSION=""
ARCH=""
DO_BUILD=1
DO_BUNDLE=1

usage() {
    cat <<'EOF'
Build a distributable popterm .dmg.

Usage:
  packaging/macos/package.sh [options]

Options:
  --build-dir DIR    CMake build directory (default: <repo>/build)
  --no-build         use an existing build directory as-is
  --no-bundle        keep Homebrew library paths (skip dylibbundler)
  --output-dir DIR   where to write the .dmg (default: <repo>/dist)
  --version VERSION  artifact version (default: project(VERSION))
  --arch ARCH        artifact architecture label (default: binary arch)
  -h, --help         show this help

Environment:
  POPTERM_CODESIGN_IDENTITY  Developer ID Application identity. Unset or "-"
                             produces an ad-hoc signature.
  POPTERM_NOTARY_PROFILE     notarytool keychain profile. Notarization runs
                             only when this is set (and requires an identity).

The default --bundle step needs dylibbundler (brew install dylibbundler); it
copies Homebrew dylibs into the app and rewrites their install names.
EOF
}

die() {
    printf 'popterm package: error: %s\n' "$*" >&2
    exit 1
}

note() {
    printf 'popterm package: %s\n' "$*"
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
        --no-bundle)
            DO_BUNDLE=0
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

[ "$(uname -s)" = "Darwin" ] || die "this script only builds macOS dmg images"
for tool in hdiutil codesign ditto; do
    command -v "$tool" >/dev/null 2>&1 || die "required tool not found: $tool"
done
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
    *[!0-9A-Za-z.+_-]*) die "invalid version '$VERSION'" ;;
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

APP="$BUILD_DIR/popterm.app"
APP_BIN="$APP/Contents/MacOS/popterm"
[ -d "$APP" ] || die "app bundle not found: $APP (build first, or drop --no-build)"
[ -x "$APP_BIN" ] || die "executable not found in bundle: $APP_BIN"

if [ -z "$ARCH" ]; then
    ARCH=$(uname -m)
    if command -v lipo >/dev/null 2>&1; then
        lipo_archs=$(lipo -archs "$APP_BIN" 2>/dev/null || true)
        case "$lipo_archs" in
            *" "*) ARCH=universal ;;
            "") ;;
            *) ARCH=$lipo_archs ;;
        esac
    fi
fi
case "$ARCH" in
    *[!0-9A-Za-z_-]*) die "invalid architecture label '$ARCH'" ;;
esac

IDENTITY="${POPTERM_CODESIGN_IDENTITY:-}"
PROFILE="${POPTERM_NOTARY_PROFILE:-}"
if [ -n "$PROFILE" ] && { [ -z "$IDENTITY" ] || [ "$IDENTITY" = "-" ]; }; then
    die "POPTERM_NOTARY_PROFILE needs POPTERM_CODESIGN_IDENTITY (ad-hoc code cannot be notarized)"
fi
if [ -n "$PROFILE" ]; then
    command -v xcrun >/dev/null 2>&1 || die "xcrun not found (install Xcode command line tools)"
    command -v spctl >/dev/null 2>&1 || die "spctl not found"
fi

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/popterm-dmg.XXXXXX")
cleanup() {
    rm -rf "$STAGE"
}
trap cleanup EXIT HUP INT TERM

mkdir -p "$STAGE/root"
ditto "$APP" "$STAGE/root/popterm.app"
ln -s /Applications "$STAGE/root/Applications"

APP_STAGE="$STAGE/root/popterm.app"
FRAMEWORKS="$APP_STAGE/Contents/Frameworks"

if [ "$DO_BUNDLE" -eq 1 ]; then
    command -v dylibbundler >/dev/null 2>&1 || die \
        "dylibbundler not found (brew install dylibbundler) or pass --no-bundle"
    note "bundling non-system dylibs into Contents/Frameworks"
    dylibbundler -od -b -ns \
        -x "$APP_STAGE/Contents/MacOS/popterm" \
        -d "$FRAMEWORKS" \
        -p "@executable_path/../Frameworks"
    if otool -L "$APP_STAGE/Contents/MacOS/popterm" | \
        grep -E '/opt/homebrew|/usr/local'; then
        die "the executable still references non-system libraries"
    fi
    if find "$FRAMEWORKS" -type f -name '*.dylib' -exec otool -L {} \; | \
        grep -E '/opt/homebrew|/usr/local'; then
        die "bundled libraries still reference non-system paths"
    fi
else
    note "--no-bundle: keeping Homebrew library paths"
fi

SIGNED_WITH_IDENTITY=0
if [ -n "$IDENTITY" ] && [ "$IDENTITY" != "-" ]; then
    note "signing with identity: $IDENTITY"
    # Sign nested dylibs before the outer bundle so the Developer ID
    # signature covers every Mach-O in Contents/Frameworks.
    for lib in "$FRAMEWORKS"/*.dylib; do
        [ -e "$lib" ] || continue
        codesign --force --options runtime --timestamp --sign "$IDENTITY" "$lib"
    done
    codesign --force --options runtime --timestamp --sign "$IDENTITY" \
        "$APP_STAGE"
    SIGNED_WITH_IDENTITY=1
else
    note "POPTERM_CODESIGN_IDENTITY is not set; ad-hoc signing"
    for lib in "$FRAMEWORKS"/*.dylib; do
        [ -e "$lib" ] || continue
        codesign --force --sign - "$lib"
    done
    codesign --force --deep --sign - "$APP_STAGE"
fi
codesign --verify --deep --strict --verbose=2 "$APP_STAGE"

mkdir -p "$OUTPUT_DIR"
DMG="$OUTPUT_DIR/popterm-${VERSION}-macos-${ARCH}.dmg"
rm -f "$DMG"

note "creating $DMG"
hdiutil create \
    -volname "popterm ${VERSION}" \
    -srcfolder "$STAGE/root" \
    -ov -format UDZO \
    "$DMG"
hdiutil verify "$DMG"

if [ "$SIGNED_WITH_IDENTITY" -eq 1 ]; then
    note "signing the disk image"
    codesign --force --timestamp --sign "$IDENTITY" "$DMG"
    codesign --verify --verbose=2 "$DMG"
fi

if [ -z "$PROFILE" ]; then
    if [ "$SIGNED_WITH_IDENTITY" -eq 1 ]; then
        note "POPTERM_NOTARY_PROFILE is not set; skipping notarization"
        note "the dmg is Developer ID signed but NOT notarized"
    else
        note "POPTERM_NOTARY_PROFILE is not set; skipping notarization"
        note "the dmg is ad-hoc signed and NOT notarized"
        note "other Macs need a Gatekeeper override (see docs/packaging.md)"
    fi
else
    SUBMIT_LOG="$STAGE/notarytool.log"
    note "submitting $DMG for notarization (profile: $PROFILE)"
    if ! xcrun notarytool submit "$DMG" --keychain-profile "$PROFILE" \
        --wait >"$SUBMIT_LOG" 2>&1; then
        cat "$SUBMIT_LOG" >&2
        die "notarytool submission failed"
    fi
    cat "$SUBMIT_LOG"
    grep -q 'status: Accepted' "$SUBMIT_LOG" || \
        die "notarization was not accepted (log above; rerun with 'xcrun notarytool log <id> --keychain-profile $PROFILE')"

    note "stapling notarization ticket"
    xcrun stapler staple "$DMG"
    xcrun stapler validate "$DMG"

    note "assessing with Gatekeeper"
    spctl --assess --type open --context context:primary-signature \
        --verbose=2 "$DMG"
fi

SIZE=$(du -h "$DMG" | cut -f 1)
note "artifact: $DMG ($SIZE)"
