"""Automated release planning, verification, and reproducible bundle assembly for DROS."""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import re
import shutil
import tarfile
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

from dros_build.fit_image import MIB
from dros_build.loader import build_matrix_plan, load_all_boards, load_upstreams

SEMVER_TAG_RE = re.compile(r"^v\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$")
SAFE_TAG_RE = re.compile(r"^[0-9A-Za-z][0-9A-Za-z._+-]{0,127}$")
VALID_PUBLISH_MODES = ("draft", "prerelease", "release", "artifacts-only")


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def classify_release_tag(tag: str, *, require_semver: bool = False) -> dict[str, Any]:
    """Validate a release tag and classify whether it is SemVer / pre-release."""
    cleaned = tag.strip()
    if (
        not cleaned
        or ".." in cleaned
        or "/" in cleaned
        or "\\" in cleaned
        or any(ch.isspace() for ch in cleaned)
        or not SAFE_TAG_RE.match(cleaned)
    ):
        raise ValueError(f"Invalid release tag: {tag!r}")

    is_semver = bool(SEMVER_TAG_RE.match(cleaned))
    if require_semver and not is_semver:
        raise ValueError(f"Release tag must follow SemVer (vX.Y.Z[-pre]): {tag!r}")

    base = cleaned.split("+", 1)[0]
    is_prerelease = "-" in base
    return {
        "tag": cleaned,
        "is_semver": is_semver,
        "is_prerelease": is_prerelease,
    }


def resolve_release_policy(
    *,
    event_name: str,
    tag: str,
    publish_mode: str = "draft",
    skip_qemu: bool = False,
) -> dict[str, Any]:
    """Resolve publishing visibility and Gate 4 QEMU policy for a workflow run."""
    mode = publish_mode.strip() or "draft"
    if mode not in VALID_PUBLISH_MODES:
        raise ValueError(
            f"Invalid publish_mode {publish_mode!r}; "
            f"expected one of {', '.join(VALID_PUBLISH_MODES)}"
        )

    info = classify_release_tag(tag, require_semver=False)
    if event_name == "push":
        if not info["tag"].startswith("v"):
            raise ValueError(f"Push tag trigger expects a 'v*' tag, got {tag!r}")
        return {
            "tag": info["tag"],
            "is_semver": info["is_semver"],
            "should_publish": True,
            "is_draft": False,
            "is_prerelease": bool(info["is_prerelease"]),
            "run_qemu": True,  # Never allow skipping Gate 4 QEMU on tag pushes.
            "publish_mode": "prerelease" if info["is_prerelease"] else "release",
        }

    run_qemu = not skip_qemu
    if mode == "artifacts-only":
        return {
            "tag": info["tag"],
            "is_semver": info["is_semver"],
            "should_publish": False,
            "is_draft": False,
            "is_prerelease": False,
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    if mode == "draft":
        return {
            "tag": info["tag"],
            "is_semver": info["is_semver"],
            "should_publish": True,
            "is_draft": True,
            "is_prerelease": bool(info["is_prerelease"]),
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    if mode == "prerelease":
        return {
            "tag": info["tag"],
            "is_semver": info["is_semver"],
            "should_publish": True,
            "is_draft": False,
            "is_prerelease": True,
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    return {
        "tag": info["tag"],
        "is_semver": info["is_semver"],
        "should_publish": True,
        "is_draft": False,
        "is_prerelease": False,
        "run_qemu": run_qemu,
        "publish_mode": mode,
    }


def _parse_csv(raw: str) -> list[str]:
    return [item.strip() for item in raw.split(",") if item.strip()]


def filter_matrix_plan(
    plan: dict[str, list[dict[str, Any]]],
    *,
    boards_csv: str = "",
    suites_csv: str = "",
) -> dict[str, list[dict[str, Any]]]:
    """Filter a deduplicated build matrix plan by optional comma-separated board/suite lists."""
    all_images = list(plan.get("image_jobs", []))
    all_kernels = list(plan.get("kernel_jobs", []))

    known_boards = {str(job["board"]) for job in all_images}
    known_suites = {str(job["suite"]) for job in all_images}

    req_boards = _parse_csv(boards_csv)
    req_suites = _parse_csv(suites_csv)

    unknown_boards = sorted(set(req_boards) - known_boards)
    if unknown_boards:
        raise ValueError(f"Unknown board(s) in filter: {', '.join(unknown_boards)}")
    unknown_suites = sorted(set(req_suites) - known_suites)
    if unknown_suites:
        raise ValueError(f"Unknown suite(s) in filter: {', '.join(unknown_suites)}")

    board_set = set(req_boards)
    suite_set = set(req_suites)
    kept_images = [
        job
        for job in all_images
        if (not board_set or str(job["board"]) in board_set)
        and (not suite_set or str(job["suite"]) in suite_set)
    ]
    if not kept_images:
        raise ValueError("Filtered release matrix is empty")

    needed_kernels = {(str(job["target"]), str(job["kernel_stream"])) for job in kept_images}
    kept_kernels = [
        job
        for job in all_kernels
        if (str(job["target"]), str(job["kernel_stream"])) in needed_kernels
    ]
    return {
        "kernel_jobs": kept_kernels,
        "image_jobs": kept_images,
    }


def _collect_debs(
    kernel_deb_dir: Path | None,
    userspace_deb_dir: Path | None,
) -> dict[str, Path]:
    """Collect .deb files recursively under kernel/userspace dirs into normalized archive paths."""
    collected: dict[str, tuple[Path, str]] = {}

    def _add(label: str, path: Path) -> None:
        digest = _sha256_file(path)
        if label in collected:
            prev_path, prev_digest = collected[label]
            if prev_digest != digest:
                raise ValueError(
                    f"Duplicate .deb archive entry {label!r} with mismatched SHA-256: "
                    f"{prev_path} ({prev_digest}) vs {path} ({digest})"
                )
            return
        collected[label] = (path, digest)

    if kernel_deb_dir is not None and kernel_deb_dir.is_dir():
        for deb in sorted(kernel_deb_dir.rglob("*.deb")):
            bucket = "userspace" if deb.parent.name == "userspace" else "kernel"
            _add(f"{bucket}/{deb.name}", deb)

    if userspace_deb_dir is not None and userspace_deb_dir.is_dir():
        for deb in sorted(userspace_deb_dir.rglob("*.deb")):
            bucket = "kernel" if deb.parent.name == "kernel" else "userspace"
            _add(f"{bucket}/{deb.name}", deb)

    return {label: pair[0] for label, pair in sorted(collected.items())}


def _write_reproducible_tar_gz(archive_path: Path, entries: dict[str, Path]) -> str:
    """Write a deterministic gzip-compressed tarball with zeroed mtime and root ownership."""
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0) as gz:
        with tarfile.open(fileobj=gz, mode="w", format=tarfile.USTAR_FORMAT) as tf:
            for arcname in sorted(entries):
                src = entries[arcname]
                data = src.read_bytes()
                info = tarfile.TarInfo(name=arcname)
                info.size = len(data)
                info.mode = 0o644
                info.uid = 0
                info.gid = 0
                info.uname = "root"
                info.gname = "root"
                info.mtime = 0
                tf.addfile(info, io.BytesIO(data))
    archive_path.write_bytes(buf.getvalue())
    return _sha256_file(archive_path)


def _upstream_summary(lock_data: dict[str, Any]) -> dict[str, dict[str, Any]]:
    summary: dict[str, dict[str, Any]] = {}
    for name, info in sorted((lock_data.get("upstreams") or {}).items()):
        if not isinstance(info, dict) or not info.get("enabled", True):
            continue
        entry: dict[str, Any] = {"role": info.get("role")}
        if info.get("version"):
            entry["version"] = str(info["version"])
        if info.get("commit"):
            entry["commit"] = str(info["commit"])
        if info.get("branch"):
            entry["branch"] = str(info["branch"])
        summary[str(name)] = entry
    return summary


def _render_release_notes(
    *,
    tag: str,
    commit_sha: str | None,
    kernel_stream: str,
    kernel_version: str | None,
    suites: list[str],
    qemu_verified: bool,
    images: list[dict[str, Any]],
    debs_archive: dict[str, Any] | None,
    deb_names: list[str],
) -> str:
    qemu_line = (
        "PASS (all release images verified via `qemu-system-aarch64` + `nandsim`)"
        if qemu_verified
        else "SKIPPED (manual debug override)"
    )
    kver_text = kernel_version or kernel_stream
    lines = [
        f"## DROS {tag}",
        "",
        f"- **Commit**: `{commit_sha or 'unknown'}`",
        f"- **Kernel**: Linux `{kver_text}` LTS (`{kernel_stream}`)",
        f"- **Debian suites**: {', '.join(f'`{s}`' for s in suites)}",
        f"- **Gate 4 QEMU Verification**: {qemu_line}",
        "",
        "### Firmware Images (`.itb`)",
        "",
        "| Board | Debian Suite | File | Size (MiB) | SHA-256 |",
        "| :--- | :--- | :--- | ---: | :--- |",
    ]
    for img in images:
        board_label = f"{img['vendor']} {img['model']} ({img['variant']})"
        lines.append(
            f"| {board_label} | `{img['suite']}` | `{img['filename']}` | "
            f"{img['size_mib']:.2f} / {img['max_fit_size_mib']} | `{img['sha256']}` |"
        )

    lines.append("")
    if debs_archive is not None:
        lines.extend(
            [
                "### Self-Built Debian Packages",
                "",
                f"- Bundle: `{debs_archive['filename']}` "
                f"({debs_archive['size_bytes']} B, SHA-256 `{debs_archive['sha256']}`)",
                f"- Contains ({len(deb_names)}): " + ", ".join(f"`{n}`" for n in deb_names),
                "",
            ]
        )

    lines.extend(
        [
            "### Verify Checksums",
            "",
            "```sh",
            "sha256sum -c SHA256SUMS",
            "```",
            "",
            "### Flashing & First-Boot SSH",
            "",
            "- Stock release images do **not** embed SSH public keys. Connect over the serial "
            "console (`115200 8N1`) on first boot to set the `root` password or install SSH keys, "
            "or rebuild locally with `SSH_AUTHORIZED_KEYS`.",
            "- On devices already running DROS, upgrade atomically with "
            "`fit-sysupgrade <image.itb>`.",
            "",
        ]
    )
    return "\n".join(lines)


def prepare_release_bundle(
    repo_root: Path,
    *,
    tag: str,
    images_dir: Path,
    out_dir: Path,
    kernel_deb_dir: Path | None = None,
    userspace_deb_dir: Path | None = None,
    commit_sha: str | None = None,
    qemu_verified: bool = True,
    boards_csv: str = "",
    suites_csv: str = "",
    require_complete_matrix: bool = True,
) -> dict[str, Any]:
    """Assemble and checksum all GitHub Release assets into out_dir."""
    tag_info = classify_release_tag(tag)
    resolved_tag = str(tag_info["tag"])

    filtered = filter_matrix_plan(
        build_matrix_plan(repo_root),
        boards_csv=boards_csv,
        suites_csv=suites_csv,
    )
    boards_map = load_all_boards(repo_root)
    lock_data = load_upstreams(repo_root)

    # Index candidate .itb files recursively (handles nested download-artifact@v4 directories).
    indexed_itbs: dict[str, tuple[Path, str]] = {}
    if images_dir.is_dir():
        for candidate in sorted(images_dir.rglob("*.itb")):
            digest = _sha256_file(candidate)
            if candidate.name in indexed_itbs:
                prev_path, prev_digest = indexed_itbs[candidate.name]
                if prev_digest != digest:
                    raise ValueError(
                        f"Duplicate image {candidate.name!r} with mismatched SHA-256: "
                        f"{prev_path} ({prev_digest}) vs {candidate} ({digest})"
                    )
                continue
            indexed_itbs[candidate.name] = (candidate, digest)

    missing: list[str] = []
    selected_jobs: list[tuple[dict[str, Any], str, Path, str]] = []
    for job in filtered["image_jobs"]:
        fname = f"dros-{job['suite']}-{job['kernel_stream']}-{job['board']}.itb"
        if fname not in indexed_itbs:
            missing.append(fname)
            continue
        src_path, src_digest = indexed_itbs[fname]
        selected_jobs.append((job, fname, src_path, src_digest))

    if missing and require_complete_matrix:
        raise FileNotFoundError(
            f"Missing expected release FIT image(s) in {images_dir}: {', '.join(missing)}"
        )
    if not selected_jobs:
        raise FileNotFoundError(f"No matching FIT .itb images found in {images_dir}")

    out_dir.mkdir(parents=True, exist_ok=True)
    images_meta: list[dict[str, Any]] = []
    asset_hashes: dict[str, str] = {}

    for job, fname, src_path, src_digest in sorted(selected_jobs, key=lambda item: item[1]):
        size_bytes = src_path.stat().st_size
        max_mib = int(job["max_fit_size_mib"])
        if size_bytes > max_mib * MIB:
            raise ValueError(
                f"Image {fname} exceeds FIT gate: {size_bytes} B > "
                f"{max_mib} MiB ({max_mib * MIB} B)"
            )
        dest_path = out_dir / fname
        if src_path.resolve() != dest_path.resolve():
            shutil.copy2(src_path, dest_path)

        board = boards_map[str(job["board"])]
        images_meta.append(
            {
                "filename": fname,
                "board": board.id,
                "vendor": board.vendor,
                "model": board.model,
                "variant": board.variant,
                "suite": str(job["suite"]),
                "kernel_stream": str(job["kernel_stream"]),
                "size_bytes": size_bytes,
                "size_mib": round(size_bytes / MIB, 2),
                "max_fit_size_mib": max_mib,
                "sha256": src_digest,
            }
        )
        asset_hashes[fname] = src_digest

    deb_entries = _collect_debs(kernel_deb_dir, userspace_deb_dir)
    debs_archive_meta: dict[str, Any] | None = None
    if deb_entries:
        arc_name = f"dros-debs-{resolved_tag}-arm64.tar.gz"
        arc_path = out_dir / arc_name
        arc_sha = _write_reproducible_tar_gz(arc_path, deb_entries)
        debs_archive_meta = {
            "filename": arc_name,
            "size_bytes": arc_path.stat().st_size,
            "sha256": arc_sha,
            "entries": sorted(deb_entries),
        }
        asset_hashes[arc_name] = arc_sha

    kernel_streams = sorted({item["kernel_stream"] for item in images_meta})
    primary_stream = kernel_streams[0]
    kernel_version: str | None = None
    upstreams_map = lock_data.get("upstreams") or {}
    if f"linux-{primary_stream}" in upstreams_map:
        raw_ver = upstreams_map[f"linux-{primary_stream}"].get("version")
        if raw_ver:
            kernel_version = str(raw_ver)

    suites = sorted({item["suite"] for item in images_meta})
    manifest = {
        "schema_version": 1,
        "tag": resolved_tag,
        "is_prerelease": bool(tag_info["is_prerelease"]),
        "commit_sha": commit_sha,
        "built_at": datetime.now(UTC).isoformat().replace("+00:00", "Z"),
        "qemu_verified": bool(qemu_verified),
        "complete_matrix": len(missing) == 0,
        "kernel_stream": primary_stream,
        "kernel_version": kernel_version,
        "upstreams": _upstream_summary(lock_data),
        "images": images_meta,
        "debs_archive": debs_archive_meta,
    }
    manifest_path = out_dir / "release-manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    asset_hashes["release-manifest.json"] = _sha256_file(manifest_path)

    sums_path = out_dir / "SHA256SUMS"
    sums_lines = [f"{asset_hashes[name]}  {name}\n" for name in sorted(asset_hashes)]
    sums_path.write_text("".join(sums_lines), encoding="utf-8")

    notes_path = out_dir / "RELEASE_NOTES.md"
    notes_path.write_text(
        _render_release_notes(
            tag=resolved_tag,
            commit_sha=commit_sha,
            kernel_stream=primary_stream,
            kernel_version=kernel_version,
            suites=suites,
            qemu_verified=qemu_verified,
            images=images_meta,
            debs_archive=debs_archive_meta,
            deb_names=sorted(deb_entries),
        ),
        encoding="utf-8",
    )

    assets = sorted([*asset_hashes.keys(), "SHA256SUMS"])
    return {
        "tag": resolved_tag,
        "out_dir": str(out_dir),
        "images": images_meta,
        "missing_images": missing,
        "debs_archive": debs_archive_meta,
        "manifest_path": str(manifest_path),
        "sha256sums_path": str(sums_path),
        "notes_path": str(notes_path),
        "assets": assets,
    }
