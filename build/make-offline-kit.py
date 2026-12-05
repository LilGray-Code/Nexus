#!/usr/bin/env python3
"""Build and verify a deterministic offline Nexus developer/recovery kit."""
from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import subprocess
import tarfile
from pathlib import Path, PurePosixPath

MANIFEST = "OFFLINE-KIT-MANIFEST.TXT"
REQUIRED_FILES = {
    "README.md",
    "kernel/src/main.c",
    "kernel/src/xhci.c",
    "kernel/include/nexus/app.h",
    "installer/installer_journal.c",
    "sdk/Makefile",
    "docs/release/ISO-RELEASE.md",
    "docs/updates/RECOVERY.md",
    "docs/hardware/driver-compatibility.csv",
    "docs/hardware/INPUT-DEVICE-COMPATIBILITY.md",
}
MAX_FILES = 4096
MAX_UNPACKED_BYTES = 64 * 1024 * 1024


def tracked_paths(root: Path) -> list[Path]:
    result = subprocess.run(
        ["git", "ls-files", "-z"],
        cwd=root,
        check=True,
        stdout=subprocess.PIPE,
    )
    paths: list[Path] = []
    for raw in result.stdout.split(b"\0"):
        if not raw:
            continue
        rel = raw.decode("utf-8")
        if not include_path(rel):
            continue
        path = root / rel
        if path.is_symlink() or not path.is_file():
            continue
        paths.append(path)
    return sorted(paths, key=lambda p: p.relative_to(root).as_posix())


def include_path(name: str) -> bool:
    if name in {"README.md"}:
        return True
    prefixes = (
        "boot/",
        "kernel/include/",
        "kernel/src/",
        "kernel/tests/",
        "installer/",
        "sdk/",
        "system/",
        "docs/",
        "toolchain/",
        ".github/workflows/",
    )
    if name.startswith(prefixes):
        if name.startswith(("sdk/build/", "kernel/build/")):
            return False
        return True
    if name.startswith("build/"):
        if name.startswith((
            "build/deps/", "build/limine-binary/", "build/iso-root/",
            "build/system-pack/", "build/offline-kit/",
        )):
            return False
        return Path(name).suffix.lower() in {".py", ".sh", ".md"}
    return False


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def safe_name(name: str) -> bool:
    path = PurePosixPath(name)
    return (
        not path.is_absolute()
        and bool(path.parts)
        and all(part not in {"", ".", ".."} for part in path.parts)
        and "\\" not in name
    )


def make_archive(root: Path, output: Path) -> tuple[int, int]:
    files = tracked_paths(root)
    names = [p.relative_to(root).as_posix() for p in files]
    if len(names) > MAX_FILES:
        raise RuntimeError(f"offline kit exceeds {MAX_FILES} source files")
    missing = REQUIRED_FILES - set(names)
    if missing:
        raise RuntimeError("offline kit is missing required source files: " +
                           ", ".join(sorted(missing)))

    payloads = [(name, path.read_bytes()) for name, path in zip(names, files)]
    unpacked_bytes = sum(len(data) for _, data in payloads)
    if unpacked_bytes > MAX_UNPACKED_BYTES:
        raise RuntimeError(
            f"offline kit source content is {unpacked_bytes} bytes; "
            f"limit is {MAX_UNPACKED_BYTES}"
        )

    manifest_lines = [
        "NEXUS OFFLINE DEVELOPER AND RECOVERY KIT",
        "FORMAT=1",
        "ARCHITECTURE=x86_64",
        f"FILE_COUNT={len(payloads)}",
        f"UNPACKED_BYTES={unpacked_bytes}",
    ]
    manifest_lines.extend(
        f"FILE\t{digest(data)}\t{len(data)}\t{name}"
        for name, data in payloads
    )
    manifest = ("\n".join(manifest_lines) + "\n").encode("utf-8")

    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as raw:
        with gzip.GzipFile(
            fileobj=raw, mode="wb", filename="", mtime=0, compresslevel=9
        ) as compressed:
            with tarfile.open(
                fileobj=compressed, mode="w|", format=tarfile.PAX_FORMAT
            ) as archive:
                manifest_info = tarfile.TarInfo(MANIFEST)
                manifest_info.size = len(manifest)
                manifest_info.mode = 0o644
                manifest_info.uid = 0
                manifest_info.gid = 0
                manifest_info.uname = "root"
                manifest_info.gname = "root"
                manifest_info.mtime = 0
                archive.addfile(manifest_info, io.BytesIO(manifest))
                for name, data in payloads:
                    info = tarfile.TarInfo(name)
                    info.size = len(data)
                    source = root / name
                    info.mode = 0o755 if source.stat().st_mode & 0o111 else 0o644
                    info.uid = 0
                    info.gid = 0
                    info.uname = "root"
                    info.gname = "root"
                    info.mtime = 0
                    archive.addfile(info, io.BytesIO(data))

    verify_archive(output)
    return len(payloads), output.stat().st_size


def verify_archive(path: Path) -> tuple[int, int]:
    if not path.is_file() or path.stat().st_size == 0:
        raise RuntimeError(f"offline kit archive is missing or empty: {path}")
    entries: dict[str, bytes] = {}
    unpacked_bytes = 0
    with gzip.open(path, "rb") as compressed:
        with tarfile.open(fileobj=compressed, mode="r|") as archive:
            for member in archive:
                if not safe_name(member.name):
                    raise RuntimeError(f"unsafe offline kit path: {member.name!r}")
                if not member.isfile() or member.name in entries:
                    raise RuntimeError(
                        f"offline kit contains a non-regular or duplicate entry: {member.name}"
                    )
                if member.size < 0 or member.size > MAX_UNPACKED_BYTES:
                    raise RuntimeError(f"offline kit member is oversized: {member.name}")
                stream = archive.extractfile(member)
                if stream is None:
                    raise RuntimeError(f"offline kit member cannot be read: {member.name}")
                data = stream.read()
                if len(data) != member.size:
                    raise RuntimeError(f"offline kit member is truncated: {member.name}")
                unpacked_bytes += len(data)
                if unpacked_bytes > MAX_UNPACKED_BYTES:
                    raise RuntimeError("offline kit unpacked size exceeds safety limit")
                entries[member.name] = data

    if MANIFEST not in entries:
        raise RuntimeError("offline kit has no integrity manifest")
    manifest_lines = entries[MANIFEST].decode("utf-8").splitlines()
    if len(manifest_lines) < 5 or manifest_lines[0] != (
        "NEXUS OFFLINE DEVELOPER AND RECOVERY KIT"
    ):
        raise RuntimeError("offline kit manifest header is invalid")
    fields = dict(
        line.split("=", 1) for line in manifest_lines[1:5] if "=" in line
    )
    payload_names = set(entries) - {MANIFEST}
    if fields.get("FORMAT") != "1" or fields.get("ARCHITECTURE") != "x86_64":
        raise RuntimeError("offline kit manifest format or architecture is invalid")
    if fields.get("FILE_COUNT") != str(len(payload_names)):
        raise RuntimeError("offline kit manifest file count is inconsistent")
    if fields.get("UNPACKED_BYTES") != str(
        sum(len(data) for name, data in entries.items() if name != MANIFEST)
    ):
        raise RuntimeError("offline kit manifest unpacked byte count is inconsistent")

    declared: dict[str, tuple[str, int]] = {}
    for line in manifest_lines[5:]:
        parts = line.split("\t", 3)
        if len(parts) != 4 or parts[0] != "FILE":
            raise RuntimeError("offline kit manifest contains a malformed file record")
        _, expected_hash, raw_size, name = parts
        if not safe_name(name) or name in declared:
            raise RuntimeError(f"offline kit manifest path is unsafe or repeated: {name}")
        try:
            declared[name] = (expected_hash, int(raw_size, 10))
        except ValueError as exc:
            raise RuntimeError(f"offline kit size is invalid for {name}") from exc
    if set(declared) != payload_names:
        raise RuntimeError("offline kit manifest does not describe every archived file")
    for name, data in entries.items():
        if name == MANIFEST:
            continue
        expected_hash, expected_size = declared[name]
        if len(data) != expected_size or digest(data) != expected_hash:
            raise RuntimeError(f"offline kit checksum/size mismatch: {name}")

    missing = REQUIRED_FILES - payload_names
    if missing:
        raise RuntimeError("offline kit is missing required content: " +
                           ", ".join(sorted(missing)))
    return len(payload_names), path.stat().st_size


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--output", type=Path)
    group.add_argument("--verify", type=Path)
    args = parser.parse_args()
    if args.output is not None:
        count, size = make_archive(Path.cwd(), args.output.resolve())
        print(f"NEXUS OFFLINE KIT VERIFIED files={count} archive_bytes={size}")
    else:
        count, size = verify_archive(args.verify.resolve())
        print(f"NEXUS OFFLINE KIT VERIFIED files={count} archive_bytes={size}")


if __name__ == "__main__":
    main()
