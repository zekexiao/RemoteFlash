#!/usr/bin/env python3
"""Publish assets to the rolling `alpha` prerelease.

The Windows and Android workflows both attach to the same `alpha` release on
every push to main, and they run concurrently on the same commit. Neither job
may delete and recreate the release, because the other one would race it and
lose its assets. This helper creates the release only when it is missing,
uploads with --clobber, and prunes stale assets by a platform-specific glob so
each job only ever removes the files it owns.
"""

from __future__ import annotations

import argparse
import fnmatch
import subprocess
import sys
from pathlib import Path

TAG = "alpha"
NOTES = (
    "Continuous alpha builds of the newest main commit. Assets are replaced on "
    "every push. Not a stable release."
)


def gh(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["gh", *args], text=True, capture_output=True)


def fail(done: subprocess.CompletedProcess[str], action: str) -> None:
    raise SystemExit(f"error: {action} failed: {done.stderr.strip()}")


def release_exists() -> bool:
    return gh("release", "view", TAG, "--json", "tagName").returncode == 0


def asset_names() -> list[str]:
    listed = gh("release", "view", TAG, "--json", "assets", "--jq", ".assets[].name")
    if listed.returncode != 0:
        fail(listed, f"listing the assets of {TAG}")
    return [line for line in listed.stdout.splitlines() if line]


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--hash", required=True, help="short commit hash shown in the title")
    parser.add_argument(
        "--prune",
        action="append",
        default=[],
        metavar="GLOB",
        help="delete stale assets matching this glob (repeatable); the given assets are kept",
    )
    parser.add_argument("assets", nargs="+", help="files to attach")
    args = parser.parse_args(argv)

    files = [Path(asset) for asset in args.assets]
    missing = [str(path) for path in files if not path.is_file()]
    if missing:
        raise SystemExit(f"error: no such asset: {', '.join(missing)}")

    title = f"alpha ({args.hash})"
    if not release_exists():
        created = gh("release", "create", TAG, "--prerelease", "--title", title, "--notes", NOTES)
        # The other platform's job may win the create race; that is not an error.
        if created.returncode != 0 and not release_exists():
            fail(created, f"creating {TAG}")

    uploaded = gh("release", "upload", TAG, *map(str, files), "--clobber")
    if uploaded.returncode != 0:
        fail(uploaded, f"uploading to {TAG}")

    kept = {path.name for path in files}
    stale = [
        name
        for name in asset_names()
        if name not in kept and any(fnmatch.fnmatch(name, pattern) for pattern in args.prune)
    ]
    for name in stale:
        deleted = gh("release", "delete-asset", TAG, name, "--yes")
        if deleted.returncode != 0:
            fail(deleted, f"deleting the stale asset {name}")

    # Keep the title on the commit whose assets were just published.
    edited = gh("release", "edit", TAG, "--title", title)
    if edited.returncode != 0:
        fail(edited, f"updating {TAG}")

    print(f"{TAG}: {title} ({len(files)} asset(s), {len(stale)} stale removed)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
