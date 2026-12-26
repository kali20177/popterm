#!/usr/bin/env python3
"""Generate the update.json manifest for a stable popterm release.

Usage:
  release-manifest.py --version 0.0.3 --tag v0.0.3 \
      --repo kali20177/popterm \
      --page https://github.com/kali20177/popterm/releases/tag/v0.0.3 \
      --output dist/update.json \
      [--notes-file packaging/UPDATE_NOTES.md] \
      [--published-at 2026-12-25T00:00:00Z] \
      dist/*.dmg dist/*.deb

The manifest is a release asset consumed by popterm's built-in update check.
It must list exactly the expected release artifacts (macOS arm64 dmg and the
three Ubuntu amd64 debs); a missing or unrecognized artifact is an error so a
partial release never publishes a broken feed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import NamedTuple

SCHEMA = 1


class AssetTarget(NamedTuple):
    platform: str
    arch: str
    distro: str
    release: str

DMG_RE = re.compile(r"^popterm-(?P<version>.+)-macos-(?P<arch>[a-z0-9]+)\.dmg$")
DEB_RE = re.compile(
    r"^popterm_(?P<version>[^_]+)_(?P<arch>[^_]+)_(?P<distro>[a-z]+)"
    r"(?P<release>[0-9.]+)\.deb$"
)

EXPECTED = (
    AssetTarget("macos", "arm64", "", ""),
    AssetTarget("linux", "amd64", "ubuntu", "22.04"),
    AssetTarget("linux", "amd64", "ubuntu", "24.04"),
    AssetTarget("linux", "amd64", "ubuntu", "26.04"),
)


def fail(message: str) -> None:
    print(f"release-manifest: error: {message}", file=sys.stderr)
    raise SystemExit(1)


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def classify(path: Path, version: str) -> AssetTarget:
    name = path.name
    match = DMG_RE.match(name)
    if match:
        if match.group("version") != version:
            fail(f"{name}: version does not match --version {version}")
        return AssetTarget("macos", match.group("arch"), "", "")
    match = DEB_RE.match(name)
    if match:
        if match.group("version") != version:
            fail(f"{name}: version does not match --version {version}")
        return AssetTarget(
            "linux",
            match.group("arch"),
            match.group("distro"),
            match.group("release"),
        )
    fail(f"unrecognized release artifact: {name}")
    raise AssertionError("unreachable")


def build_manifest(args: argparse.Namespace) -> dict:
    assets = []
    seen: dict[AssetTarget, str] = {}
    for raw in args.artifacts:
        path = Path(raw)
        if not path.is_file():
            fail(f"artifact is not a file: {raw}")
        key = classify(path, args.version)
        if key in seen:
            fail(f"duplicate artifact for {key}: {seen[key]} and {path.name}")
        seen[key] = path.name
        assets.append(
            {
                "platform": key.platform,
                "arch": key.arch,
                "distro": key.distro,
                "release": key.release,
                "name": path.name,
                "url": (
                    f"https://github.com/{args.repo}/releases/download/"
                    f"{args.tag}/{path.name}"
                ),
                "sha256": sha256_file(path),
                "size": path.stat().st_size,
            }
        )

    missing = [key for key in EXPECTED if key not in seen]
    if missing:
        fail(
            "missing release artifacts: "
            + ", ".join("/".join(part for part in key if part) for key in missing)
        )
    unexpected = [key for key in seen if key not in EXPECTED]
    if unexpected:
        fail(f"unexpected release artifact set: {unexpected}")

    order = {key: index for index, key in enumerate(EXPECTED)}
    assets.sort(
        key=lambda asset: order[
            AssetTarget(
                asset["platform"],
                asset["arch"],
                asset["distro"],
                asset["release"],
            )
        ]
    )

    notes = ""
    if args.notes_file:
        notes_path = Path(args.notes_file)
        if not notes_path.is_file():
            fail(f"notes file not found: {args.notes_file}")
        notes = notes_path.read_text(encoding="utf-8").strip()

    published_at = args.published_at
    if not published_at:
        published_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    if not re.match(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$", published_at):
        fail(f"--published-at must be UTC ISO-8601 (YYYY-MM-DDTHH:MM:SSZ): {published_at}")

    return {
        "schema": SCHEMA,
        "version": args.version,
        "tag": args.tag,
        "page": args.page,
        "published_at": published_at,
        "notes": notes,
        "assets": assets,
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate update.json for a popterm release."
    )
    parser.add_argument("--version", required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--repo", required=True, help="owner/name on GitHub")
    parser.add_argument("--page", required=True, help="release page URL")
    parser.add_argument("--output", required=True)
    parser.add_argument("--notes-file", default="")
    parser.add_argument("--published-at", default="")
    parser.add_argument("artifacts", nargs="+")
    args = parser.parse_args()

    if not re.match(r"^\d+\.\d+\.\d+$", args.version):
        fail(f"--version must be numeric XYZ: {args.version}")
    if not re.match(r"^v" + re.escape(args.version) + r"$", args.tag):
        fail(f"--tag must be v{args.version}: {args.tag}")
    if not args.page.startswith("https://"):
        fail(f"--page must be an https:// URL: {args.page}")

    manifest = build_manifest(args)
    output = Path(args.output)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    print(f"wrote {output} ({len(manifest['assets'])} assets)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
