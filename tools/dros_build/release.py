"""Automated release planning, verification, and reproducible bundle assembly for DROS."""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import re
import shutil
import tarfile
import urllib.error
import urllib.request
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

import yaml

from dros_build.fit_image import MIB
from dros_build.loader import build_matrix_plan, load_all_boards, load_upstreams

SEMVER_TAG_RE = re.compile(r"^v\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$")
SAFE_TAG_RE = re.compile(r"^[0-9A-Za-z][0-9A-Za-z._+-]{0,127}$")
COMPOSITE_VERSION_RE = re.compile(
    r"^(?P<base>latest|v\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+?)?)"
    r"-deb(?P<debian_version>\d+(?:\.\d+)*)"
    r"-k(?P<kernel_version>\d+\.\d+(?:\.\d+)?)$"
)
_BAD_BASE_SUFFIX_RE = re.compile(r"-deb\d|-k\d+\.\d")
SHORT_VERSION_INPUT_RE = re.compile(r"^(?P<v>v?)(?P<ver>\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)$")
_DEBIAN_RELEASE_VERSION_RE = re.compile(r"^Version:\s*([0-9]+(?:\.[0-9]+)*)\s*$", re.MULTILINE)
VALID_PUBLISH_MODES = ("auto", "release", "prerelease", "draft", "artifacts-only")


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def resolve_locked_kernel_version(repo_root: Path, kernel_stream: str = "6.18") -> str:
    """Return the exact kernel version locked in upstreams.lock.yaml for kernel_stream."""
    lock_data = load_upstreams(repo_root)
    upstreams = lock_data.get("upstreams") or {}
    key = f"linux-{kernel_stream}"
    entry = upstreams.get(key)
    if not isinstance(entry, dict) or not entry.get("version"):
        raise ValueError(f"Missing locked version for upstream '{key}' in upstreams.lock.yaml")
    return str(entry["version"]).strip()


def fetch_debian_point_version(
    repo_root: Path,
    suite: str = "bookworm",
    *,
    timeout: float = 10.0,
) -> str:
    """Fetch the current Debian point release (e.g. '12.15') from the suite Release file."""
    suite_path = repo_root / "suites" / suite / "suite.yaml"
    if not suite_path.is_file():
        raise FileNotFoundError(f"Suite config not found: {suite_path}")
    suite_cfg = yaml.safe_load(suite_path.read_text(encoding="utf-8"))
    if not isinstance(suite_cfg, dict):
        raise ValueError(f"Expected YAML mapping in {suite_path}")

    codename = str(suite_cfg.get("codename") or suite).strip()
    mirror = str((suite_cfg.get("mirrors") or {}).get("main") or "https://deb.debian.org/debian")
    mirror = mirror.rstrip("/")
    candidates = [f"{mirror}/dists/{codename}/Release"]
    fallback_url = f"https://deb.debian.org/debian/dists/{codename}/Release"
    if fallback_url not in candidates:
        candidates.append(fallback_url)

    last_err: Exception | None = None
    for url in candidates:
        for _ in range(2):
            req = urllib.request.Request(
                url,
                headers={
                    "Range": "bytes=0-8191",
                    "User-Agent": "dros-build/1.0",
                },
            )
            try:
                with urllib.request.urlopen(req, timeout=timeout) as resp:
                    header_text = resp.read(8192).decode("utf-8", errors="replace")
                match = _DEBIAN_RELEASE_VERSION_RE.search(header_text)
                if match:
                    return match.group(1)
                last_err = RuntimeError(f"No 'Version:' header found in {url}")
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                last_err = exc
    raise RuntimeError(
        f"Failed to determine Debian point version for '{codename}': {last_err}"
    )


def resolve_upstream_versions(
    repo_root: Path,
    *,
    suite: str = "bookworm",
    kernel_stream: str = "6.18",
    debian_version: str | None = None,
    kernel_version: str | None = None,
) -> dict[str, str]:
    """Resolve Debian point version and locked Linux kernel version."""
    resolved_deb = (
        debian_version.strip()
        if debian_version and debian_version.strip()
        else fetch_debian_point_version(repo_root, suite)
    )
    resolved_kern = (
        kernel_version.strip()
        if kernel_version and kernel_version.strip()
        else resolve_locked_kernel_version(repo_root, kernel_stream)
    )
    return {
        "suite": suite,
        "debian_version": resolved_deb,
        "kernel_stream": kernel_stream,
        "kernel_version": resolved_kern,
    }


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

    cm = COMPOSITE_VERSION_RE.match(cleaned)
    if cm:
        base = cm.group("base")
        if _BAD_BASE_SUFFIX_RE.search(base):
            raise ValueError(f"Invalid release tag: {tag!r}")
        if base == "latest":
            is_semver = False
            is_prerelease = True
        else:
            is_semver = bool(SEMVER_TAG_RE.match(base))
            is_prerelease = "-" in base
        if require_semver and not is_semver:
            raise ValueError(f"Release tag must follow SemVer (vX.Y.Z[-pre]): {tag!r}")
        return {
            "tag": cleaned,
            "is_semver": is_semver,
            "is_prerelease": is_prerelease,
        }

    if cleaned == "latest":
        if require_semver:
            raise ValueError(f"Release tag must follow SemVer (vX.Y.Z[-pre]): {tag!r}")
        return {
            "tag": "latest",
            "is_semver": False,
            "is_prerelease": True,
        }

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


def resolve_release_version(
    raw_tag: str,
    *,
    event_name: str,
    debian_version: str,
    kernel_version: str,
) -> dict[str, Any]:
    """Compose/validate composite release version labels and rolling Git tag targets."""
    cleaned = raw_tag.strip()
    deb_ver = debian_version.strip()
    kern_ver = kernel_version.strip()
    if not deb_ver or not kern_ver:
        raise ValueError("debian_version and kernel_version are required")

    if event_name == "push":
        if not cleaned or not cleaned.startswith("v"):
            raise ValueError(f"Push tag trigger expects a 'v*' tag, got {raw_tag!r}")
        classify_release_tag(cleaned)
        cm = COMPOSITE_VERSION_RE.match(cleaned)
        if cm:
            if cm.group("base") == "latest":
                raise ValueError(f"Push tag trigger expects a 'v*' tag, got {raw_tag!r}")
            if cm.group("kernel_version") != kern_ver:
                raise ValueError(
                    f"Tag kernel version k{cm.group('kernel_version')} "
                    f"does not match locked kernel {kern_ver}"
                )
            if cm.group("debian_version") != deb_ver:
                raise ValueError(
                    f"Tag Debian version deb{cm.group('debian_version')} "
                    f"does not match Debian {deb_ver}"
                )
            return {
                "release_tag": cleaned,
                "version_label": cleaned,
                "base_version": cm.group("base"),
                "debian_version": deb_ver,
                "kernel_version": kern_ver,
                "is_rolling_latest": False,
                "cleanup_pushed_tag": "",
            }
        if "+" in cleaned or not SEMVER_TAG_RE.match(cleaned):
            raise ValueError(
                f"Push tag must be SemVer 'vX.Y.Z[-pre]' or composite "
                f"'vX.Y.Z[-pre]-deb<ver>-k<ver>', got {raw_tag!r}"
            )
        composite = f"{cleaned}-deb{deb_ver}-k{kern_ver}"
        return {
            "release_tag": composite,
            "version_label": composite,
            "base_version": cleaned,
            "debian_version": deb_ver,
            "kernel_version": kern_ver,
            "is_rolling_latest": False,
            "cleanup_pushed_tag": cleaned,
        }

    if event_name != "workflow_dispatch":
        raise ValueError(f"Unsupported release event_name: {event_name!r}")

    if not cleaned or cleaned == "latest":
        label = f"latest-deb{deb_ver}-k{kern_ver}"
        return {
            "release_tag": "latest",
            "version_label": label,
            "base_version": "latest",
            "debian_version": deb_ver,
            "kernel_version": kern_ver,
            "is_rolling_latest": True,
            "cleanup_pushed_tag": "",
        }

    classify_release_tag(cleaned)
    cm = COMPOSITE_VERSION_RE.match(cleaned)
    if cm:
        if cm.group("kernel_version") != kern_ver:
            raise ValueError(
                f"Tag kernel version k{cm.group('kernel_version')} "
                f"does not match locked kernel {kern_ver}"
            )
        if cm.group("debian_version") != deb_ver:
            raise ValueError(
                f"Tag Debian version deb{cm.group('debian_version')} "
                f"does not match Debian {deb_ver}"
            )
        is_latest = cm.group("base") == "latest"
        return {
            "release_tag": "latest" if is_latest else cleaned,
            "version_label": cleaned,
            "base_version": cm.group("base"),
            "debian_version": deb_ver,
            "kernel_version": kern_ver,
            "is_rolling_latest": is_latest,
            "cleanup_pushed_tag": "",
        }

    sm = SHORT_VERSION_INPUT_RE.match(cleaned)
    if sm:
        base = f"v{sm.group('ver')}"
        composite = f"{base}-deb{deb_ver}-k{kern_ver}"
        return {
            "release_tag": composite,
            "version_label": composite,
            "base_version": base,
            "debian_version": deb_ver,
            "kernel_version": kern_ver,
            "is_rolling_latest": False,
            "cleanup_pushed_tag": "",
        }

    raise ValueError(f"Invalid DROS release version: {raw_tag!r}")


def resolve_release_policy(
    *,
    event_name: str,
    tag: str,
    publish_mode: str = "auto",
    skip_qemu: bool = False,
    debian_version: str | None = None,
    kernel_version: str | None = None,
) -> dict[str, Any]:
    """Resolve publishing visibility and Gate 4 QEMU policy for a workflow run."""
    mode = publish_mode.strip() or "auto"
    if mode not in VALID_PUBLISH_MODES:
        raise ValueError(
            f"Invalid publish_mode {publish_mode!r}; "
            f"expected one of {', '.join(VALID_PUBLISH_MODES)}"
        )

    if debian_version is not None and kernel_version is not None:
        ver_info = resolve_release_version(
            tag,
            event_name=event_name,
            debian_version=debian_version,
            kernel_version=kernel_version,
        )
        release_tag = str(ver_info["release_tag"])
        version_label = str(ver_info["version_label"])
        is_rolling_latest = bool(ver_info["is_rolling_latest"])
        cleanup_pushed_tag = str(ver_info["cleanup_pushed_tag"])
        info = classify_release_tag(version_label)
        eff_deb: str | None = str(ver_info["debian_version"])
        eff_kern: str | None = str(ver_info["kernel_version"])
    else:
        cleaned = tag.strip()
        if event_name == "workflow_dispatch" and cleaned in ("", "latest"):
            release_tag = "latest"
            version_label = "latest"
            is_rolling_latest = True
            cleanup_pushed_tag = ""
            info = classify_release_tag("latest")
        else:
            info = classify_release_tag(cleaned, require_semver=False)
            release_tag = str(info["tag"])
            version_label = release_tag
            is_rolling_latest = release_tag == "latest"
            cleanup_pushed_tag = ""
        eff_deb = debian_version
        eff_kern = kernel_version

    common = {
        "tag": release_tag,
        "version_label": version_label,
        "is_rolling_latest": is_rolling_latest,
        "cleanup_pushed_tag": cleanup_pushed_tag,
        "debian_version": eff_deb,
        "kernel_version": eff_kern,
        "is_semver": info["is_semver"],
    }

    if event_name == "push":
        if not tag.strip().startswith("v"):
            raise ValueError(f"Push tag trigger expects a 'v*' tag, got {tag!r}")
        is_pre = bool(info["is_prerelease"])
        return {
            **common,
            "should_publish": True,
            "is_draft": False,
            "is_prerelease": is_pre,
            "run_qemu": True,  # Never allow skipping Gate 4 QEMU on tag pushes.
            "publish_mode": "prerelease" if is_pre else "release",
        }

    run_qemu = not skip_qemu
    if mode == "artifacts-only":
        return {
            **common,
            "should_publish": False,
            "is_draft": False,
            "is_prerelease": False,
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    if mode == "auto":
        is_pre = bool(is_rolling_latest or info["is_prerelease"])
        return {
            **common,
            "should_publish": True,
            "is_draft": False,
            "is_prerelease": is_pre,
            "run_qemu": run_qemu,
            "publish_mode": "prerelease" if is_pre else "release",
        }
    if mode == "draft":
        return {
            **common,
            "should_publish": True,
            "is_draft": True,
            "is_prerelease": bool(is_rolling_latest or info["is_prerelease"]),
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    if mode == "prerelease":
        return {
            **common,
            "should_publish": True,
            "is_draft": False,
            "is_prerelease": True,
            "run_qemu": run_qemu,
            "publish_mode": mode,
        }
    return {
        **common,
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
    version_label: str,
    commit_sha: str | None,
    kernel_stream: str,
    kernel_version: str | None,
    debian_version: str | None,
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
    suite_list = ", ".join(f"`{s}`" for s in suites)
    debian_line = (
        f"- **Debian Base**: Debian `{debian_version}` ({suite_list})"
        if debian_version
        else f"- **Debian suites**: {suite_list}"
    )
    lines = [
        f"## DROS {version_label}",
        "",
        f"- **Release Tag**: `{tag}`",
        f"- **Commit**: `{commit_sha or 'unknown'}`",
        debian_line,
        f"- **Kernel**: Linux `{kver_text}` LTS (`{kernel_stream}`)",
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
            "- Stock release images do **not** embed SSH public keys. Connect over an isolated "
            "direct LAN link with `ssh -tt root@192.168.1.1` (the initial `root` password is "
            "empty and forces an immediate change on first login) or over the serial console "
            "(`115200 8N1`). You can also rebuild locally with `SSH_AUTHORIZED_KEYS`.",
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
    version_label: str | None = None,
    debian_version: str | None = None,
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

    effective_label = (version_label or resolved_tag).strip()
    label_info = classify_release_tag(effective_label)
    resolved_label = str(label_info["tag"])

    resolved_deb_ver = debian_version.strip() if debian_version else None
    if resolved_deb_ver is None:
        cm = COMPOSITE_VERSION_RE.match(resolved_label)
        if cm:
            resolved_deb_ver = cm.group("debian_version")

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
        target_fname = f"dros-{resolved_label}-{job['board']}.itb"
        legacy_fname = f"dros-{job['suite']}-{job['kernel_stream']}-{job['board']}.itb"
        if target_fname in indexed_itbs:
            src_path, src_digest = indexed_itbs[target_fname]
        elif legacy_fname in indexed_itbs:
            src_path, src_digest = indexed_itbs[legacy_fname]
        else:
            missing.append(target_fname)
            continue
        selected_jobs.append((job, target_fname, src_path, src_digest))

    if missing and require_complete_matrix:
        raise FileNotFoundError(
            f"Missing expected release FIT image(s) in {images_dir}: {', '.join(missing)}"
        )
    if not selected_jobs:
        raise FileNotFoundError(f"No matching FIT .itb images found in {images_dir}")

    out_dir.mkdir(parents=True, exist_ok=True)
    images_meta: list[dict[str, Any]] = []
    asset_hashes: dict[str, str] = {}

    for job, target_fname, src_path, src_digest in sorted(
        selected_jobs, key=lambda item: item[1]
    ):
        size_bytes = src_path.stat().st_size
        max_mib = int(job["max_fit_size_mib"])
        if size_bytes > max_mib * MIB:
            raise ValueError(
                f"Image {target_fname} exceeds FIT gate: {size_bytes} B > "
                f"{max_mib} MiB ({max_mib * MIB} B)"
            )
        dest_path = out_dir / target_fname
        if src_path.resolve() != dest_path.resolve():
            shutil.copy2(src_path, dest_path)

        board = boards_map[str(job["board"])]
        images_meta.append(
            {
                "filename": target_fname,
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
        asset_hashes[target_fname] = src_digest

    deb_entries = _collect_debs(kernel_deb_dir, userspace_deb_dir)
    debs_archive_meta: dict[str, Any] | None = None
    if deb_entries:
        arc_name = f"dros-debs-{resolved_label}-arm64.tar.gz"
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
        "version_label": resolved_label,
        "is_prerelease": bool(label_info["is_prerelease"]),
        "commit_sha": commit_sha,
        "built_at": datetime.now(UTC).isoformat().replace("+00:00", "Z"),
        "qemu_verified": bool(qemu_verified),
        "complete_matrix": len(missing) == 0,
        "debian_version": resolved_deb_ver,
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
            version_label=resolved_label,
            commit_sha=commit_sha,
            kernel_stream=primary_stream,
            kernel_version=kernel_version,
            debian_version=resolved_deb_ver,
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
        "version_label": resolved_label,
        "debian_version": resolved_deb_ver,
        "kernel_version": kernel_version,
        "out_dir": str(out_dir),
        "images": images_meta,
        "missing_images": missing,
        "debs_archive": debs_archive_meta,
        "manifest_path": str(manifest_path),
        "sha256sums_path": str(sums_path),
        "notes_path": str(notes_path),
        "assets": assets,
    }
