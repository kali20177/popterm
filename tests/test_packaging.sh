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

# 3. Release manifest: generated from the four expected artifacts, with
#    sha256, size, URLs and optional notes; a missing artifact fails.
command -v python3 >/dev/null 2>&1 ||
    fail "python3 is required for the update manifest check"
MANIFEST="$WORK/manifest"
mkdir -p "$MANIFEST/dist"
printf 'macos dmg bytes' >"$MANIFEST/dist/popterm-0.0.3-macos-arm64.dmg"
printf 'ubuntu 22.04 deb' >"$MANIFEST/dist/popterm_0.0.3_amd64_ubuntu22.04.deb"
printf 'ubuntu 24.04 deb' >"$MANIFEST/dist/popterm_0.0.3_amd64_ubuntu24.04.deb"
printf 'ubuntu 26.04 deb' >"$MANIFEST/dist/popterm_0.0.3_amd64_ubuntu26.04.deb"
printf '## 更新\n\n- 支持更新检查\n' >"$MANIFEST/notes.md"
python3 "$SOURCE_DIR/packaging/release-manifest.py" \
    --version 0.0.3 --tag v0.0.3 --repo kali20177/popterm \
    --page https://github.com/kali20177/popterm/releases/tag/v0.0.3 \
    --notes-file "$MANIFEST/notes.md" \
    --published-at 2026-12-25T00:00:00Z \
    --output "$MANIFEST/update.json" \
    "$MANIFEST"/dist/* >/dev/null
python3 - "$MANIFEST" <<'PY'
import hashlib
import json
import pathlib
import sys

work = pathlib.Path(sys.argv[1])
manifest = json.loads((work / "update.json").read_text(encoding="utf-8"))
assert manifest["schema"] == 1
assert manifest["version"] == "0.0.3"
assert manifest["tag"] == "v0.0.3"
assert manifest["page"] == (
    "https://github.com/kali20177/popterm/releases/tag/v0.0.3"
)
assert manifest["published_at"] == "2026-12-25T00:00:00Z"
assert manifest["notes"].startswith("## 更新")
assert len(manifest["assets"]) == 4
by_kind = {
    (a["platform"], a["arch"], a["distro"], a["release"]): a
    for a in manifest["assets"]
}
mac = by_kind[("macos", "arm64", "", "")]
assert mac["url"] == (
    "https://github.com/kali20177/popterm/releases/download/v0.0.3/"
    "popterm-0.0.3-macos-arm64.dmg"
)
for release in ("22.04", "24.04", "26.04"):
    asset = by_kind[("linux", "amd64", "ubuntu", release)]
    name = f"popterm_0.0.3_amd64_ubuntu{release}.deb"
    assert asset["name"] == name
    assert asset["url"] == (
        f"https://github.com/kali20177/popterm/releases/download/v0.0.3/{name}"
    )
for asset in manifest["assets"]:
    data = (work / "dist" / asset["name"]).read_bytes()
    assert asset["size"] == len(data)
    assert asset["sha256"] == hashlib.sha256(data).hexdigest()
PY
mv "$MANIFEST/dist/popterm-0.0.3-macos-arm64.dmg" "$MANIFEST/macos.dmg"
if python3 "$SOURCE_DIR/packaging/release-manifest.py" \
    --version 0.0.3 --tag v0.0.3 --repo kali20177/popterm \
    --page https://github.com/kali20177/popterm/releases/tag/v0.0.3 \
    --output "$MANIFEST/missing.json" \
    "$MANIFEST"/dist/* >"$MANIFEST/missing.log" 2>&1; then
    fail "manifest generator accepted a release with a missing asset"
fi
mv "$MANIFEST/macos.dmg" "$MANIFEST/dist/popterm-0.0.3-macos-arm64.dmg"
python3 "$SOURCE_DIR/packaging/release-manifest.py" \
    --version 0.0.3 --tag v0.0.3 --repo kali20177/popterm \
    --page https://github.com/kali20177/popterm/releases/tag/v0.0.3 \
    --published-at 2026-12-25T00:00:00Z \
    --output "$MANIFEST/no-notes.json" \
    "$MANIFEST"/dist/* >/dev/null
python3 - "$MANIFEST/no-notes.json" <<'PY'
import json
import sys

manifest = json.load(open(sys.argv[1], encoding="utf-8"))
assert manifest["notes"] == ""
PY

echo "packaging checks passed"
