"""YAML loader, inheritance resolver, and repository validator for DROS."""

from __future__ import annotations

from pathlib import Path
from typing import Any

import yaml

from dros_build.models import (
    FeatureSpec,
    GateConfig,
    KernelStream,
    MatrixBoardEntry,
    MatrixConfig,
    ResolvedBoard,
    SuiteEntry,
)

FORBIDDEN_CUSTOM_PATHS = ("/etc/dros", "/etc/config/", "/etc/board.json", "/etc/airoha-pon/")
VALID_KERNEL_CHANNELS = ("latest-lts", "pinned-lts", "stable", "mainline", "pinned")


def _load_yaml(path: Path) -> dict[str, Any]:
    if not path.is_file():
        raise FileNotFoundError(f"YAML file not found: {path}")
    data = yaml.safe_load(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Expected YAML mapping in {path}")
    return data


def _deep_merge(base: dict[str, Any], override: dict[str, Any]) -> dict[str, Any]:
    merged: dict[str, Any] = dict(base)
    for key, value in override.items():
        if key == "capabilities" and isinstance(value, list):
            caps = list(merged.get("capabilities", []))
            for item in value:
                item_str = str(item)
                if item_str.startswith("!"):
                    remove_name = item_str[1:]
                    caps = [c for c in caps if c != remove_name]
                elif item_str not in caps:
                    caps.append(item_str)
            merged["capabilities"] = caps
        elif isinstance(value, dict) and isinstance(merged.get(key), dict):
            merged[key] = _deep_merge(merged[key], value)
        else:
            merged[key] = value
    return merged


def find_repo_root(start: Path | None = None) -> Path:
    current = (start or Path.cwd()).resolve()
    for candidate in (current, *current.parents):
        if (candidate / "matrix.yaml").is_file() and (candidate / "upstreams.lock.yaml").is_file():
            return candidate
    raise FileNotFoundError("Could not locate DROS repository root (matrix.yaml missing)")


def load_upstreams(repo_root: Path) -> dict[str, Any]:
    return _load_yaml(repo_root / "upstreams.lock.yaml")


def load_matrix(repo_root: Path) -> MatrixConfig:
    raw = _load_yaml(repo_root / "matrix.yaml")
    gates_raw = raw["gates"]
    gates = GateConfig(
        max_fit_size_mib=int(gates_raw["max_fit_size_mib"]),
        max_uncompressed_kernel_mib=int(gates_raw["max_uncompressed_kernel_mib"]),
    )
    kernels = [
        KernelStream(
            id=str(item["id"]),
            tier=int(item["tier"]),
            enabled=bool(item["enabled"]),
            upstream=str(item["upstream"]),
            patch_dir=str(item["patch_dir"]),
            description=str(item.get("description", "")),
        )
        for item in raw.get("kernel_streams", [])
    ]
    suites = [
        SuiteEntry(
            id=str(item["id"]),
            codename=str(item["codename"]),
            release=str(item["release"]),
            enabled=bool(item["enabled"]),
            tier=int(item["tier"]),
        )
        for item in raw.get("debian_suites", [])
    ]
    boards = [
        MatrixBoardEntry(
            id=str(item["id"]),
            path=str(item["path"]),
            enabled=bool(item["enabled"]),
        )
        for item in raw.get("boards", [])
    ]
    return MatrixConfig(
        gates=gates,
        kernel_streams=kernels,
        debian_suites=suites,
        boards=boards,
    )


def load_features(repo_root: Path) -> dict[str, FeatureSpec]:
    features: dict[str, FeatureSpec] = {}
    features_root = repo_root / "features"
    if not features_root.is_dir():
        return features
    for manifest in sorted(features_root.glob("*/feature.yaml")):
        raw = _load_yaml(manifest)
        fid = str(raw["id"])
        rootfs_rel = raw.get("rootfs_dir")
        rootfs_dir = (manifest.parent / str(rootfs_rel)) if rootfs_rel else None
        features[fid] = FeatureSpec(
            id=fid,
            description=str(raw.get("description", "")),
            packages=[str(p) for p in raw.get("packages", [])],
            replaces_packages=[str(p) for p in raw.get("replaces_packages", [])],
            enable_services=[str(s) for s in raw.get("enable_services", [])],
            kconfig_fragment=str(raw.get("kconfig_fragment", "")),
            rootfs_dir=rootfs_dir,
            enabled_by_default=bool(raw.get("enabled_by_default", True)),
            requires=[str(r) for r in raw.get("requires", [])],
        )
    return features


def _load_board_raw(
    repo_root: Path, board_path: Path, seen: set[Path] | None = None
) -> dict[str, Any]:
    visited = set() if seen is None else set(seen)
    resolved = board_path.resolve()
    if resolved in visited:
        raise ValueError(f"Circular board inheritance detected at {resolved}")
    visited.add(resolved)

    child = _load_yaml(resolved)
    inherits = child.pop("inherits", None)
    if not inherits:
        return child
    parent = _load_board_raw(repo_root, repo_root / str(inherits), visited)
    return _deep_merge(parent, child)


def _expand_capabilities(
    board_id: Any,
    raw_caps: list[str],
    feature_map: dict[str, FeatureSpec],
) -> list[str]:
    missing_caps = [c for c in raw_caps if c not in feature_map]
    if missing_caps:
        raise ValueError(f"Board {board_id} references unknown features: {missing_caps}")

    expanded: list[str] = []
    visited: set[str] = set()
    visiting: list[str] = []

    def visit(fid: str, *, required_by: str | None = None) -> None:
        if fid in visited:
            return
        if fid in visiting:
            cycle = " -> ".join([*visiting[visiting.index(fid) :], fid])
            raise ValueError(f"Circular feature requires detected for board {board_id}: {cycle}")
        if fid not in feature_map:
            raise ValueError(
                f"Board {board_id} feature '{required_by}' requires unknown feature: {fid}"
            )
        visiting.append(fid)
        for req in feature_map[fid].requires:
            visit(req, required_by=fid)
        visiting.pop()
        visited.add(fid)
        expanded.append(fid)

    for cap in raw_caps:
        visit(cap)
    return expanded


def resolve_board(
    repo_root: Path,
    board_rel_path: str | Path,
    features: dict[str, FeatureSpec] | None = None,
) -> ResolvedBoard:
    feature_map = load_features(repo_root) if features is None else features
    rel_path = Path(board_rel_path)
    board_path = rel_path if rel_path.is_absolute() else (repo_root / rel_path)
    merged = _load_board_raw(repo_root, board_path)

    raw_caps = [str(c) for c in merged.get("capabilities", [])]
    caps = _expand_capabilities(merged.get("id"), raw_caps, feature_map)

    replaced: set[str] = set()
    for cap in caps:
        replaced.update(feature_map[cap].replaces_packages)

    packages: list[str] = []
    enable_services: list[str] = []
    kconfig_fragments: list[str] = []
    rootfs_dirs: list[Path] = []
    for cap in caps:
        spec = feature_map[cap]
        for pkg in spec.packages:
            if pkg not in replaced and pkg not in packages:
                packages.append(pkg)
        for svc in spec.enable_services:
            if svc not in enable_services:
                enable_services.append(svc)
        if spec.kconfig_fragment.strip():
            kconfig_fragments.append(spec.kconfig_fragment.strip())
        if spec.rootfs_dir is not None and spec.rootfs_dir.is_dir():
            rootfs_dirs.append(spec.rootfs_dir)

    target = merged["target"]
    boot = merged["boot"]
    return ResolvedBoard(
        id=str(merged["id"]),
        vendor=str(merged["vendor"]),
        model=str(merged["model"]),
        variant=str(merged.get("variant", "Standard")),
        target_family=str(target["family"]),
        target_subtarget=str(target["subtarget"]),
        arch=str(target["arch"]),
        kernel_loadaddr=str(boot["kernel_loadaddr"]),
        dtb=str(boot["dtb"]),
        dt_overlays=[str(o) for o in boot.get("dt_overlays", [])],
        max_fit_size_mib=int(boot["max_fit_size_mib"]),
        max_uncompressed_kernel_mib=int(boot["max_uncompressed_kernel_mib"]),
        flash=dict(boot.get("flash", {})),
        nvmem=dict(merged.get("nvmem", {})),
        network=dict(merged.get("network", {})),
        capabilities=caps,
        packages=packages,
        enable_services=enable_services,
        kconfig_fragments=kconfig_fragments,
        rootfs_dirs=rootfs_dirs,
        source_path=board_path,
    )


def load_all_boards(repo_root: Path) -> dict[str, ResolvedBoard]:
    matrix = load_matrix(repo_root)
    features = load_features(repo_root)
    result: dict[str, ResolvedBoard] = {}
    for entry in matrix.boards:
        board = resolve_board(repo_root, entry.path, features)
        result[board.id] = board
    return result


def build_matrix_plan(repo_root: Path) -> dict[str, list[dict[str, Any]]]:
    matrix = load_matrix(repo_root)
    boards = load_all_boards(repo_root)

    enabled_kernels = [k for k in matrix.kernel_streams if k.enabled]
    enabled_suites = [s for s in matrix.debian_suites if s.enabled]
    enabled_boards = [boards[b.id] for b in matrix.boards if b.enabled]

    kernel_jobs_map: dict[tuple[str, str, str], dict[str, Any]] = {}
    image_jobs: list[dict[str, Any]] = []

    for kernel in enabled_kernels:
        for board in enabled_boards:
            kkey = (board.target_family, board.target_subtarget, kernel.id)
            if kkey not in kernel_jobs_map:
                kernel_jobs_map[kkey] = {
                    "target": f"{board.target_family}/{board.target_subtarget}",
                    "family": board.target_family,
                    "subtarget": board.target_subtarget,
                    "arch": board.arch,
                    "kernel_stream": kernel.id,
                    "upstream": kernel.upstream,
                    "patch_dir": kernel.patch_dir,
                }
            for suite in enabled_suites:
                image_jobs.append(
                    {
                        "board": board.id,
                        "target": f"{board.target_family}/{board.target_subtarget}",
                        "kernel_stream": kernel.id,
                        "suite": suite.codename,
                        "kernel_loadaddr": board.kernel_loadaddr,
                        "dtb": board.dtb,
                        "max_fit_size_mib": min(
                            board.max_fit_size_mib, matrix.gates.max_fit_size_mib
                        ),
                        "max_uncompressed_kernel_mib": min(
                            board.max_uncompressed_kernel_mib,
                            matrix.gates.max_uncompressed_kernel_mib,
                        ),
                    }
                )

    return {
        "kernel_jobs": list(kernel_jobs_map.values()),
        "image_jobs": image_jobs,
    }


def validate_repo(repo_root: Path) -> list[str]:
    errors: list[str] = []
    upstreams = load_upstreams(repo_root)
    upstream_map = upstreams.get("upstreams", {})
    matrix = load_matrix(repo_root)
    features = load_features(repo_root)

    if matrix.gates.max_fit_size_mib >= 64:
        errors.append(
            f"gates.max_fit_size_mib ({matrix.gates.max_fit_size_mib}) must be < 64 MiB"
        )

    policy = upstreams.get("tracking_policy")
    if not isinstance(policy, dict):
        errors.append("upstreams.lock.yaml missing required tracking_policy mapping")
    else:
        channel = str(policy.get("kernel_channel") or "")
        if channel not in VALID_KERNEL_CHANNELS:
            errors.append(
                f"tracking_policy.kernel_channel ({channel!r}) must be one of "
                f"{', '.join(VALID_KERNEL_CHANNELS)}"
            )
        if channel == "pinned-lts" and not policy.get("target_stream"):
            errors.append(
                "tracking_policy.target_stream is required when kernel_channel is 'pinned-lts'"
            )
        if channel == "pinned" and not policy.get("target_version"):
            errors.append(
                "tracking_policy.target_version is required when kernel_channel is 'pinned'"
            )
        if channel in ("latest-lts", "pinned-lts"):
            for up_name, up_info in upstream_map.items():
                if (
                    isinstance(up_info, dict)
                    and up_info.get("role") == "kernel-base"
                    and up_info.get("enabled", True)
                    and up_info.get("channel") != "longterm"
                ):
                    errors.append(
                        f"Kernel upstream '{up_name}' must declare channel: longterm "
                        f"when tracking_policy.kernel_channel is '{channel}'"
                    )

    for stream in matrix.kernel_streams:
        if stream.upstream not in upstream_map:
            errors.append(
                f"Kernel stream {stream.id} references unknown upstream {stream.upstream}"
            )

    for suite in matrix.debian_suites:
        suite_yaml = repo_root / "suites" / suite.codename / "suite.yaml"
        if not suite_yaml.is_file():
            errors.append(f"Missing suite config: {suite_yaml}")

    for entry in matrix.boards:
        try:
            board = resolve_board(repo_root, entry.path, features)
        except Exception as exc:
            errors.append(f"Failed to resolve board {entry.id}: {exc}")
            continue

        if board.id != entry.id:
            errors.append(f"Board ID mismatch: matrix={entry.id}, board.yaml={board.id}")

        target_dir = repo_root / "targets" / board.target_family / board.target_subtarget
        target_yaml = target_dir / "target.yaml"
        if not target_yaml.is_file():
            errors.append(f"Missing target definition for {board.id}: {target_yaml}")
        else:
            dtb_stem = board.dtb.removesuffix(".dtb")
            dts_file = target_dir / "dts" / f"{dtb_stem}.dts"
            if not dts_file.is_file():
                errors.append(
                    f"Board {board.id} references DTB '{board.dtb}' with no matching DTS: "
                    f"{dts_file}"
                )

        if board.max_fit_size_mib >= 64:
            errors.append(f"Board {board.id} max_fit_size_mib must be < 64 MiB")

        if (
            "airoha-en7581-npu-firmware" in board.packages
            and "airoha-en7581-mt7916-npu-firmware" in board.packages
        ):
            errors.append(f"Board {board.id} contains mutually exclusive NPU firmware packages")

        if "wifi-mt7916-wed" in board.capabilities:
            if "airoha-mt76-modules" not in board.packages:
                errors.append(
                    f"Board {board.id} enables wifi-mt7916-wed without airoha-mt76-modules"
                )
            if "airoha-en7581-mt7916-npu-firmware" not in board.packages:
                errors.append(
                    f"Board {board.id} enables wifi-mt7916-wed without MT7916 NPU firmware"
                )

        if "pon-core" in board.capabilities:
            if "pon-userspace" not in board.packages:
                errors.append(f"Board {board.id} enables pon-core without pon-userspace")
            if "pond@line0.service" not in board.enable_services:
                errors.append(
                    f"Board {board.id} enables pon-core without enabling pond@line0.service"
                )
        else:
            if "pon-userspace" in board.packages:
                errors.append(f"Board {board.id} omits pon-core but pulls in pon-userspace")
            if "pond@line0.service" in board.enable_services:
                errors.append(
                    f"Board {board.id} omits pon-core but enables pond@line0.service"
                )

        if "pon-airoha-xpon" in board.capabilities:
            if "pon-core" not in board.capabilities:
                errors.append(f"Board {board.id} enables pon-airoha-xpon without pon-core")
            if "airoha-pon-modules" not in board.packages:
                errors.append(
                    f"Board {board.id} enables pon-airoha-xpon without airoha-pon-modules"
                )
        elif "airoha-pon-modules" in board.packages:
            errors.append(
                f"Board {board.id} omits pon-airoha-xpon but pulls in airoha-pon-modules"
            )

    # Keep out-of-tree kmod package manifests aligned with the primary enabled kernel stream.
    primary_kver: str | None = None
    for stream in matrix.kernel_streams:
        if stream.enabled and isinstance(upstream_map.get(stream.upstream), dict):
            ver = upstream_map[stream.upstream].get("version")
            if ver:
                primary_kver = str(ver)
                break
    if primary_kver:
        expected_pkg_ver = f"{primary_kver}-1"
        expected_kdep = f"linux-image-{primary_kver}-dros-an7581"
        for kmod_pkg in ("airoha-pon-modules", "airoha-mt76-modules"):
            manifest_path = repo_root / "packages" / kmod_pkg / "package.yaml"
            if not manifest_path.is_file():
                continue
            manifest = _load_yaml(manifest_path)
            actual_ver = str(manifest.get("version", ""))
            if actual_ver != expected_pkg_ver:
                errors.append(
                    f"packages/{kmod_pkg}/package.yaml version ({actual_ver!r}) "
                    f"drifted from locked kernel ({expected_pkg_ver!r})"
                )
            deps = [str(d) for d in manifest.get("depends", [])]
            if expected_kdep not in deps:
                errors.append(
                    f"packages/{kmod_pkg}/package.yaml depends ({deps}) "
                    f"missing '{expected_kdep}'"
                )

    # Ensure no custom /etc/dros or OpenWrt /etc/config paths leaked into rootfs templates.
    for feature_file in (repo_root / "features").rglob("*"):
        if not feature_file.is_file() or "rootfs" not in feature_file.parts:
            continue
        rel = feature_file.as_posix()
        for forbidden in FORBIDDEN_CUSTOM_PATHS:
            if forbidden in rel:
                errors.append(f"Forbidden non-FHS path in feature overlay: {rel}")

    return errors


def stream_patch_dir(repo_root: Path, target: str, stream_id: str) -> Path:
    for stream in load_matrix(repo_root).kernel_streams:
        if stream.id == stream_id:
            base = (repo_root / "targets" / target).resolve()
            path = (base / stream.patch_dir).resolve()
            if base.parent.parent != (repo_root / "targets").resolve():
                raise ValueError(f"Invalid target: {target}")
            if (base / "patches") not in path.parents:
                raise ValueError(f"Invalid patch directory: {path}")
            return path
    raise ValueError(f"Unknown kernel stream: {stream_id}")
