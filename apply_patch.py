#!/usr/bin/env python3
"""Apply, check, revert or export the CrossDesk desktop, MCP and MiniRTC patch."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

BUNDLE = Path(__file__).resolve().parent
OVERLAY = BUNDLE / "overlay"
FULL = BUNDLE / "crossdesk-multi-selfhosted-and-transfer-close.patch"
HOOKS = BUNDLE / "hooks.patch"
LEGACY = BUNDLE / "legacy/unversioned.patch"
PREDECESSORS = (
    BUNDLE / "legacy/sp-1.0.5.patch",
    BUNDLE / "legacy/sp-1.0.4.patch",
    BUNDLE / "legacy/sp-1.0.3.patch",
    BUNDLE / "legacy/sp-1.0.2.patch",
    BUNDLE / "legacy/sp-1.0.1.patch",
    BUNDLE / "legacy/sp-1.0.0.patch",
)
MANIFEST = BUNDLE / "sp-version.json"
RTC = "deps/submodules/minirtc"
RTC_PATCH = "deps/patches/crossdesk-sp-minirtc.patch"
VERSION_HEADER = "apps/desktop/src/config_center/custom_patch_version.h"


def git(repo, *args, data=None, env=None, check=True):
    result = subprocess.run(["git", *args], cwd=repo, input=data,
                            capture_output=True, env=env)
    if check and result.returncode:
        raise ValueError(result.stderr.decode("utf-8", "replace").strip()
                         or f"git {args[0]} failed in {repo}")
    return result


def oid(repo, rev):
    return git(repo, "rev-parse", "--verify", rev).stdout.decode().strip()


def read_version(header):
    match = re.search(r'^#define CROSSDESK_SP_VERSION "(\d+\.\d+\.\d+)"$',
                      header.read_text(encoding="utf-8"), re.MULTILINE)
    if not match:
        raise ValueError(f"Invalid SP version in {header}")
    version = match.group(1)
    major, minor, patch = map(int, version.split("."))
    revision = major * 10000 + minor * 100 + patch
    if max(major, minor, patch) > 99 or revision > 65535 or (
            f'#define CROSSDESK_SP_PACKAGE_REVISION "{revision}"' not in header.read_text(encoding="utf-8")):
        raise ValueError("SP version and package revision disagree")
    return version


def patch_paths(repo, patch):
    stats = git(repo, "apply", "--numstat", "-z", "-", data=patch).stdout
    return [entry.split(b"\t", 2)[2].decode() for entry in stats.split(b"\0") if entry]


@contextmanager
def temp_index(repo, base):
    # Export and three-way compatibility checks must preserve the user's index.
    with tempfile.TemporaryDirectory(prefix="crossdesk-sp-") as folder:
        env = dict(os.environ, GIT_INDEX_FILE=str(Path(folder) / "index"))
        git(repo, "read-tree", base, env=env)
        yield env


def index_diff(repo, base, paths):
    with temp_index(repo, base) as env:
        git(repo, "add", "-A", "--", *paths, env=env)
        return git(repo, "diff", "--cached", "--binary", "--full-index",
                   "--no-ext-diff", base, "--", *paths, env=env).stdout


def can_apply(repo, patch, reverse=False):
    flags = ["--reverse"] if reverse else []
    return git(repo, "apply", "--check", "--whitespace=nowarn", *flags, "-",
               data=patch, check=False).returncode == 0


def merged_delta(repo, before, after):
    # Compute old -> new on the same upstream tree, preserving other local edits.
    trees = []
    for patch in (before, after):
        with temp_index(repo, "HEAD") as env:
            git(repo, "apply", "--cached", "--3way", "--whitespace=nowarn", "-",
                data=patch, env=env)
            trees.append(git(repo, "write-tree", env=env).stdout.decode().strip())
    return git(repo, "diff", "--binary", "--full-index", *trees).stdout


def compatible_delta(repo, patch, reverse):
    if can_apply(repo, patch, reverse):
        return repo, patch, reverse
    flags = ["--reverse"] if reverse else []
    # Use a disposable index for three-way merging. Worktree and staged files
    # are only touched after every component has passed preflight.
    with temp_index(repo, "HEAD") as env:
        tracked = set(git(repo, "ls-files", "-z", env=env).stdout.decode().split("\0"))
        present = [p for p in patch_paths(repo, patch) if (repo / p).exists() or p in tracked]
        if present:
            git(repo, "add", "-A", "--", *present, env=env)
        start = git(repo, "write-tree", env=env).stdout.decode().strip()
        git(repo, "apply", "--cached", "--3way", "--whitespace=nowarn",
            *flags, "-", data=patch, env=env)
        delta = git(repo, "diff", "--cached", "--binary", "--full-index", start, env=env).stdout
    if delta and not can_apply(repo, delta):
        raise ValueError(f"Local files conflict with the patch in {repo}")
    return repo, delta, False


def plan(repo, patch, revert, legacy=None, previous=()):
    if can_apply(repo, patch, not revert):
        return repo, b"", False
    if not revert:
        # Upgrade any released SP from its verified patch tree to this one.
        predecessors = (previous,) if isinstance(previous, bytes) else previous
        for predecessor in predecessors:
            if predecessor and can_apply(repo, predecessor, True):
                patch = merged_delta(repo, predecessor, patch)
                return compatible_delta(repo, patch, False)
    if legacy and can_apply(repo, legacy, True):
        if revert:
            return repo, legacy, True
        patch = merged_delta(repo, legacy, patch)
    return compatible_delta(repo, patch, revert)


def apply_step(repo, patch, reverse):
    flags = ["--reverse"] if reverse else []
    git(repo, "apply", "--whitespace=nowarn", *flags, "-", data=patch)


def run(repo, check, revert):
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    if manifest["sp_version"] != read_version(OVERLAY / VERSION_HEADER):
        raise ValueError("SP manifest and compiled version disagree")
    # Use the installed MiniRTC patch only after verifying its enclosing diff.
    prior = next((path.read_bytes() for path in (*PREDECESSORS, LEGACY)
                  if (repo / RTC_PATCH).is_file() and path.exists()
                  and can_apply(repo, path.read_bytes(), True)), None)
    if prior:
        if not revert:
            raise ValueError("Older SP source tree detected. Use --revert before switching "
                             "to the pinned CrossDesk and MiniRTC commits, or use a clean checkout.")
        steps = [(repo, prior, True), plan(repo / RTC, (repo / RTC_PATCH).read_bytes(), True)]
    else:
        steps = [plan(repo, FULL.read_bytes(), revert),
                 plan(repo / RTC, (OVERLAY / RTC_PATCH).read_bytes(), revert)]
    changes = [step for step in steps if step[1]]
    verb = "revert" if revert else "apply"
    if check:
        status = f"ready to {verb}" if changes else "already in requested state"
    else:
        applied = []
        try:
            for step in changes:
                apply_step(*step)
                applied.append(step)
        except (OSError, ValueError):
            for root, patch, reverse in reversed(applied):
                apply_step(root, patch, not reverse)
            raise
        status = ("reverted" if revert else "applied") if changes else "already in requested state"
    print(f"SP {manifest['sp_version']}: {status} ({repo})")


def export(repo):
    rtc_base = oid(repo, f"HEAD:{RTC}")
    inner = OVERLAY / RTC_PATCH
    inner_paths = patch_paths(repo / RTC, inner.read_bytes())
    new_inner = index_diff(repo / RTC, rtc_base, inner_paths)
    (repo / RTC_PATCH).parent.mkdir(parents=True, exist_ok=True)
    (repo / RTC_PATCH).write_bytes(new_inner)

    hooks = patch_paths(repo, HOOKS.read_bytes())
    overlay = sorted(p.relative_to(OVERLAY).as_posix() for p in OVERLAY.rglob("*")
                     if p.is_file() and not any(part.startswith(".")
                         for part in p.relative_to(OVERLAY).parts))
    version = read_version(repo / VERSION_HEADER)
    hooks_diff = index_diff(repo, "HEAD", hooks)
    full_diff = index_diff(repo, "HEAD", hooks + overlay)
    for rel in overlay:
        shutil.copyfile(repo / rel, OVERLAY / rel)
    HOOKS.write_bytes(hooks_diff)
    FULL.write_bytes(full_diff)
    tag = git(repo, "describe", "--tags", "--exact-match", "HEAD", check=False).stdout.decode().strip()
    base = re.fullmatch(r"v(\d+\.\d+\.\d+)-\d{8}", tag)
    manifest = {"sp_version": version, "upstream_version": base[1] if base else None,
                "upstream_commit": oid(repo, "HEAD"),
                "minirtc_commit": rtc_base}
    MANIFEST.write_bytes((json.dumps(manifest, indent=2) + "\n").encode())
    print(f"Exported SP {version} against {manifest['upstream_commit']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", action="version", version=read_version(OVERLAY / VERSION_HEADER))
    group = parser.add_mutually_exclusive_group()
    for command in ("apply", "check", "revert", "export"):
        group.add_argument(f"--{command}", action="store_true")
    parser.add_argument("repo", nargs="?", type=Path, default=BUNDLE.parent / "crossdesk")
    args = parser.parse_args()
    repo = args.repo.expanduser().resolve()
    if not (repo / "apps/desktop").is_dir() or not (repo / RTC / ".git").exists():
        parser.error("Use the CrossDesk source checkout with its MiniRTC submodule initialized")
    if args.export:
        export(repo)
    else:
        run(repo, args.check, args.revert)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError) as exc:
        sys.exit(f"[ERROR] {exc}")
