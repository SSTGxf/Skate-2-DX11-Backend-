#!/usr/bin/env python3
"""Regenerates sdk-overlay/ and the Direct3D 11 patch from an SDK checkout.

The SDK changes for the Direct3D 11 backend are developed in a checkout of the pinned
ReXGlue SDK with all the other patches from patches/ applied and committed. This writes
what's changed since that commit in the form the build scripts use:
- New files: copied to sdk-overlay/ with the same paths.
- Changes to existing files: patches/rexglue-0.10.0-d3d11-backend.patch.

Usage: update_sdk_overlay.py <SDK checkout> <baseline commit>
"""

import pathlib
import shutil
import subprocess
import sys

PATCH_NAME = "rexglue-0.10.0-d3d11-backend.patch"


def git(checkout, *arguments):
    return subprocess.run(
        ["git", "-c", "core.quotepath=false", "-C", str(checkout), *arguments],
        check=True, capture_output=True).stdout


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    checkout, baseline = pathlib.Path(sys.argv[1]), sys.argv[2]
    root = pathlib.Path(__file__).resolve().parents[2]
    overlay = root / "sdk-overlay"

    status = git(checkout, "diff", "--name-status", "--no-renames", baseline).decode().splitlines()
    untracked = git(checkout, "ls-files", "--others", "--exclude-standard").decode().splitlines()
    added = list(untracked)
    modified = []
    for line in status:
        kind, path = line.split("\t", 1)
        if kind == "A":
            added.append(path)
        elif kind == "M":
            modified.append(path)
        else:
            sys.exit(f"Unsupported change {kind} of {path}")

    if overlay.exists():
        shutil.rmtree(overlay)
    for path in sorted(set(added)):
        destination = overlay / path
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes((checkout / path).read_bytes().replace(b"\r\n", b"\n"))
    patch = git(checkout, "diff", "--no-renames", "--no-color", baseline, "--", *sorted(modified))
    (root / "patches" / PATCH_NAME).write_bytes(patch)
    print(f"{len(set(added))} new files, {len(modified)} modified files")


if __name__ == "__main__":
    main()
