#!/usr/bin/env python3
"""Build the static CrossDesk SP download page and signed update manifest."""

from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import sys

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat, load_pem_private_key

# GitHub Releases is the sole public distribution origin for SP artifacts.
BASE_URL = "https://github.com/eigenweltWu/patch-Crossdesk/releases/download"
PLATFORMS = {
    "windows-x64": ".exe",
    "windows-x86": ".exe",
    "macos-x64": ".pkg",
    "macos-arm64": ".pkg",
    "linux-amd64": ".deb",
    "linux-arm64": ".deb",
}
MAGIC = {".exe": b"MZ", ".pkg": b"xar!", ".deb": b"!<arch>\n"}
VERSION_RE = re.compile(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}\Z")


def _version(value: str) -> str:
    value = value.removeprefix("v")
    if not VERSION_RE.fullmatch(value):
        raise ValueError(f"invalid SP version: {value!r}")
    return value


def load_signing_key(*, key_file: Path | None = None, key_pem: str | None = None,
                     key_env: str | None = None, stdin=None) -> Ed25519PrivateKey:
    """Load a PEM key without ever creating a private-key file."""
    if sum(x is not None for x in (key_file, key_pem, key_env)) > 1:
        raise ValueError("choose only one signing key source")
    if key_file is not None:
        key_pem = key_file.read_text(encoding="utf-8")
    elif key_env is not None:
        key_pem = os.environ.get(key_env)
        if key_pem is None:
            raise ValueError(f"signing key environment variable is unset: {key_env}")
    elif key_pem is None:
        key_pem = (stdin or sys.stdin).read()
    key = load_pem_private_key(key_pem.encode(), password=None)
    if not isinstance(key, Ed25519PrivateKey):
        raise ValueError("signing key must be an Ed25519 PEM private key")
    return key


def _public_hex(key: Ed25519PrivateKey) -> str:
    return key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw).hex()


def _artifact(path: Path, version: str):
    match = None
    for platform, suffix in PLATFORMS.items():
        prefix = f"crossdesk-sp-{platform}-"
        if path.name.startswith(prefix) and path.name.endswith(suffix):
            match = (platform, suffix, path.name[len(prefix):-len(suffix)])
            break
    if match is None:
        raise ValueError(f"unsupported artifact name: {path.name}")
    platform, suffix, artifact_version = match
    if artifact_version != version:
        raise ValueError(f"artifact {path.name} is not for SP {version}")
    if not path.is_file() or path.stat().st_size == 0:
        raise ValueError(f"artifact is missing or empty: {path}")
    with path.open("rb") as stream:
        if stream.read(len(MAGIC[suffix])) != MAGIC[suffix]:
            raise ValueError(f"artifact has implausible {suffix} contents: {path.name}")
    return platform, path


def _write(path: Path, data: bytes):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_bytes() != data:
        raise ValueError(f"refusing to replace immutable file: {path}")
    if not path.exists():
        path.write_bytes(data)


def _write_metadata(path: Path, data: bytes):
    """Replace generated metadata atomically; release payloads remain immutable."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(f".{path.name}.tmp-{os.getpid()}")
    temporary.write_bytes(data)
    os.replace(temporary, path)


def _version_order(value: str, patch: int = 0):
    value = _version(value).split("-", 1)[0]
    return tuple(int(part) for part in value.split(".")) + (patch,)


def _verified_previous(downloads, stage: Path, version: str, base_url: str,
                       public_key: Ed25519PublicKey, package_version: str):
    retained = {}
    for platform, item in downloads.items():
        if platform not in PLATFORMS or not isinstance(item, dict):
            continue
        filename = item.get("filename")
        expected_url = _release_url(base_url, version, filename)
        path = stage / "releases" / version / str(filename)
        if (filename != f"crossdesk-sp-{platform}-{version}{PLATFORMS[platform]}" or not path.is_file()
                or item.get("url") != expected_url):
            continue
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        if item.get("sha256") != digest or item.get("size") != path.stat().st_size:
            continue
        update = item.get("update")
        try:
            payload_text = update["payload"]
            payload = json.loads(payload_text)
            if payload != {"schema": 1, "channel": "crossdesk-sp", "platform": platform,
                           "version": version, "package_version": package_version,
                           "filename": filename, "url": expected_url,
                           "sha256": digest, "size": path.stat().st_size}:
                continue
            public_key.verify(bytes.fromhex(update["signature"]), payload_text.encode("utf-8"))
        except (KeyError, TypeError, ValueError, json.JSONDecodeError):
            continue
        retained[platform] = item
    return retained


def _signed_download(platform, version, path, base_url):
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    filename = path.name
    url = _release_url(base_url, version, filename)
    return {"url": url, "filename": filename, "sha256": digest, "size": path.stat().st_size}


def _release_url(base_url: str, version: str, filename: str) -> str:
    """Address an artifact as a GitHub release asset, never through staging."""
    return f"{base_url.rstrip('/')}/sp-{version}/{filename}"


def generate_release(artifacts, stage: Path, *, version: str, release_date: str,
                     patch: int = 0, signing_key: Ed25519PrivateKey,
                     expected_public_key: str, prior_stage: Path | None = None,
                     base_url: str = BASE_URL, upstream_version: str = "1.7.12"):
    version = _version(version)
    if not re.fullmatch(r"\d{1,5}\.\d{1,5}\.\d{1,5}", upstream_version) or any(
            int(n) > 65535 for n in upstream_version.split(".")):
        raise ValueError("invalid upstream version")
    if not re.fullmatch(r"\d{1,2}\.\d{1,2}\.\d{1,2}", version):
        raise ValueError("SP version must use three base-100 components")
    major, minor, patch_number = map(int, version.split("."))
    number = major * 10000 + minor * 100 + patch_number
    if number > 65535:
        raise ValueError("SP version overflows package metadata")
    package_version = f"{upstream_version}.{number}"
    _dt.date.fromisoformat(release_date)
    if type(patch) is not int or patch < 0:
        raise ValueError("patch must be a non-negative integer")
    expected_public_key = expected_public_key.lower()
    if not re.fullmatch(r"[0-9a-f]{64}", expected_public_key):
        raise ValueError("expected public key must be 64 lowercase hex characters")
    if _public_hex(signing_key) != expected_public_key:
        raise ValueError("signing key does not match expected public key")
    stage = Path(stage)
    if not stage.exists() and prior_stage:
        shutil.copytree(prior_stage, stage)
    stage.mkdir(parents=True, exist_ok=True)
    supplied = [_artifact(Path(p), version) for p in artifacts]
    if len({p for p, _ in supplied}) != len(supplied):
        raise ValueError("one artifact per platform is allowed")
    downloads = {}
    old_manifest = stage / "version.json"
    if old_manifest.exists():
        old = json.loads(old_manifest.read_text(encoding="utf-8"))
        old_version = old.get("version")
        if isinstance(old_version, str) and _version_order(version, patch) < _version_order(old_version, old.get("patch", 0)):
            raise ValueError(f"refusing to publish older SP {version} over {old_version}")
        if old_version == version:
            downloads.update(_verified_previous(old.get("downloads", {}), stage, version, base_url,
                                               signing_key.public_key(), package_version))
    for platform, source in supplied:
        destination = stage / "releases" / version / source.name
        _write(destination, source.read_bytes())
        item = _signed_download(platform, version, destination, base_url)
        payload = {"schema": 1, "channel": "crossdesk-sp", "platform": platform,
                   "version": version, "package_version": package_version,
                   "filename": item["filename"], "url": item["url"],
                   "sha256": item["sha256"], "size": item["size"]}
        payload_text = json.dumps(payload, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        item["update"] = {"payload": payload_text, "signature": signing_key.sign(payload_text.encode()).hex()}
        downloads[platform] = item
    manifest = {"version": version, "releaseDate": release_date, "patch": patch,
                "downloads": {key: downloads[key] for key in sorted(downloads)}}
    _write_metadata(old_manifest, (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode())
    links = "\n".join(f'<li><a href="{html.escape(item["url"], quote=True)}">{html.escape(platform)} — 下载</a></li>'
                       for platform, item in sorted(downloads.items()))
    manifest_url = f"{base_url.rstrip('/')}/sp-{version}/version.json"
    page = ("<!doctype html><meta charset=\"utf-8\"><title>CrossDesk SP 下载</title>"
            "<h1>CrossDesk SP 补丁下载</h1><p>请选择已有的系统安装包。</p><ul>" + links
            + f'</ul><p><a href="{html.escape(manifest_url, quote=True)}">更新清单</a></p>\n')
    _write_metadata(stage / "index.html", page.encode())
    return manifest


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--upstream-version", required=True)
    parser.add_argument("--release-date", required=True)
    parser.add_argument("--artifact", type=Path, action="append", required=True)
    parser.add_argument("--expected-public-key", default=os.environ.get("CROSSDESK_SP_PUBLIC_KEY", ""))
    keys = parser.add_mutually_exclusive_group()
    keys.add_argument("--private-key-file", type=Path)
    keys.add_argument("--private-key-env")
    keys.add_argument("--windows-dpapi-key", type=Path, help="CurrentUser-protected raw Ed25519 private key")
    keys.add_argument("--private-key-stdin", action="store_true",
                        help="read the PEM key from stdin (for an external DPAPI wrapper)")
    parser.add_argument("--prior-stage", type=Path)
    parser.add_argument("--patch", type=int, default=0)
    args = parser.parse_args(argv)
    if args.windows_dpapi_key:
        import win32crypt
        raw = win32crypt.CryptUnprotectData(args.windows_dpapi_key.read_bytes(), None, None, None, 1)[1]
        key = Ed25519PrivateKey.from_private_bytes(raw)
    elif args.private_key_stdin:
        key = load_signing_key()
    else:
        key = load_signing_key(key_file=args.private_key_file, key_env=args.private_key_env)
    generate_release(args.artifact, args.stage, version=args.version, release_date=args.release_date,
                     patch=args.patch, signing_key=key, expected_public_key=args.expected_public_key,
                     prior_stage=args.prior_stage, upstream_version=args.upstream_version)


if __name__ == "__main__":
    main()
