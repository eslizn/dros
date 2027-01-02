"""Automated tests for DROS configuration resolution, matrix planning, and FIT gates."""

from __future__ import annotations

import shutil
from pathlib import Path

import pytest
import yaml

from dros_build.fit_image import MIB, render_its, verify_image_gates
from dros_build.loader import (
    FORBIDDEN_CUSTOM_PATHS,
    build_matrix_plan,
    load_all_boards,
    resolve_board,
    validate_repo,
)
from dros_build.models import FeatureSpec
from dros_build.sync import (
    build_upstream_status,
    parse_upstream_commit,
    parse_upstream_source,
    scan_patch_queue,
)

REPO_ROOT = Path(__file__).resolve().parents[2]


def test_repo_validates_cleanly() -> None:
    assert validate_repo(REPO_ROOT) == []


def test_hg5382a_wired_resolution() -> None:
    boards = load_all_boards(REPO_ROOT)
    hg5382a = boards["fiberhome_hg5382a"]

    assert hg5382a.kernel_loadaddr == "0x8c000000"
    assert hg5382a.dtb == "an7581-fiberhome-hg5382a.dtb"
    assert "airoha-en7581-npu-firmware" in hg5382a.packages
    assert "phy-maxlinear-gpy211" in hg5382a.capabilities
    assert "pon-core" in hg5382a.capabilities
    assert "pon-airoha-xpon" in hg5382a.capabilities
    assert hg5382a.capabilities.index("pon-core") < hg5382a.capabilities.index("pon-airoha-xpon")
    assert "pon-userspace" in hg5382a.packages
    assert "airoha-pon-modules" in hg5382a.packages
    assert "pond@line0.service" in hg5382a.enable_services
    assert "hostapd" not in hg5382a.packages
    assert "airoha-mt76-modules" not in hg5382a.packages
    assert "airoha-en7581-mt7916-npu-firmware" not in hg5382a.packages
    assert "usb3-storage" not in hg5382a.capabilities


def test_hg5585f_ct_and_cu_inheritance() -> None:
    boards = load_all_boards(REPO_ROOT)
    ct = boards["fiberhome_hg5585f-ct"]
    cu = boards["fiberhome_hg5585f-cu"]

    for board in (ct, cu):
        assert board.kernel_loadaddr == "0x8a000000"
        assert "airoha-en7581-mt7916-npu-firmware" in board.packages
        assert "airoha-mt76-modules" in board.packages
        assert "airoha-en7581-npu-firmware" not in board.packages
        assert "wifi-mt7916-wed" in board.capabilities
        assert "usb3-storage" in board.capabilities

    assert "phy-maxlinear-gpy211" in ct.capabilities
    assert ct.network["lan_ports"][0]["speed"] == 2500

    assert "phy-maxlinear-gpy211" not in cu.capabilities
    assert cu.network["lan_ports"][0]["switch_port"] == "gsw_port1"
    assert cu.network["lan_ports"][0]["speed"] == 1000


def test_matrix_deduplication_and_next_lts_expansion(tmp_path: Path) -> None:
    plan = build_matrix_plan(REPO_ROOT)
    assert len(plan["kernel_jobs"]) == 1
    assert plan["kernel_jobs"][0]["target"] == "airoha/an7581"
    assert plan["kernel_jobs"][0]["kernel_stream"] == "6.18"
    assert len(plan["image_jobs"]) == 3
    assert {job["suite"] for job in plan["image_jobs"]} == {"bookworm"}
    assert not (REPO_ROOT / "suites" / "trixie").exists()

    # Copy minimal repo layout and enable next-lts to verify 2x3 expansion.
    repo_copy = tmp_path / "dros"
    shutil.copytree(
        REPO_ROOT,
        repo_copy,
        ignore=shutil.ignore_patterns(
            ".git", "__pycache__", "build", "out", ".pytest_cache", ".ruff_cache"
        ),
    )
    matrix_path = repo_copy / "matrix.yaml"
    matrix_data = yaml.safe_load(matrix_path.read_text(encoding="utf-8"))
    for stream in matrix_data["kernel_streams"]:
        if stream["id"] == "next-lts":
            stream["enabled"] = True
    matrix_path.write_text(yaml.safe_dump(matrix_data, sort_keys=False), encoding="utf-8")

    expanded = build_matrix_plan(repo_copy)
    assert len(expanded["kernel_jobs"]) == 2
    assert len(expanded["image_jobs"]) == 6


def test_fit_memory_window_gates() -> None:
    verify_image_gates(46 * MIB, 24 * MIB)
    with pytest.raises(ValueError, match="58 MiB"):
        verify_image_gates(59 * MIB, 24 * MIB)
    with pytest.raises(ValueError, match="36 MiB"):
        verify_image_gates(46 * MIB, 37 * MIB)
    with pytest.raises(ValueError, match="strictly below 64"):
        verify_image_gates(46 * MIB, 24 * MIB, max_fit_mib=64)


def test_render_its_uses_board_loadaddr_and_nodes() -> None:
    boards = load_all_boards(REPO_ROOT)
    its_5382 = render_its(boards["fiberhome_hg5382a"])
    its_5585 = render_its(boards["fiberhome_hg5585f-ct"])

    for text, addr in ((its_5382, "0x8c000000"), (its_5585, "0x8a000000")):
        assert "kernel-1" in text
        assert "fdt-1" in text
        assert "ramdisk-1" in text
        assert "rootfs {" in text
        assert 'loadables = "rootfs";' in text
        assert f"load = <{addr}>;" in text
        assert f"entry = <{addr}>;" in text


def test_upstream_status_and_provenance_parser(tmp_path: Path) -> None:
    status = build_upstream_status(REPO_ROOT)
    names = {item["name"] for item in status["upstreams"]}
    expected = {
        "linux-6.18",
        "openwrt",
        "airoha-mt76",
        "linux-firmware",
        "uboot-an758x",
    }
    assert expected <= names
    for removed in ("ponwrt", "openwrt-pon-drivers", "openwrt-pon-userspace"):
        assert removed not in names
    assert "targets/airoha/an7581/patches/6.18" in status["patch_queues"]

    qroot = tmp_path / "patches"
    bsp = qroot / "10-openwrt-bsp"
    bsp.mkdir(parents=True)
    patch_file = bsp / "001-test.patch"
    patch_file.write_text(
        "From: Dev <dev@example.com>\n"
        "X-Upstream-Source: openwrt/openwrt\n"
        "X-Upstream-Commit: deadbeef12345678\n\n"
        "diff --git a/a b/a\n",
        encoding="utf-8",
    )
    internal_patch = bsp / "002-internal.patch"
    internal_patch.write_text(
        "From: Dev <dev@example.com>\n"
        "X-Upstream-Source: dros/airoha-pon\n\n"
        "diff --git a/b b/b\n",
        encoding="utf-8",
    )
    assert parse_upstream_commit(patch_file) == "deadbeef12345678"
    assert parse_upstream_source(patch_file) == "openwrt/openwrt"
    assert parse_upstream_commit(internal_patch) is None
    assert parse_upstream_source(internal_patch) == "dros/airoha-pon"
    layers = {s.layer: s for s in scan_patch_queue(qroot)}
    assert layers["10-openwrt-bsp"].patch_count == 2
    assert layers["10-openwrt-bsp"].provenance_count == 2


def test_feature_requires_topological_expansion_and_errors(tmp_path: Path) -> None:
    assert "/etc/airoha-pon/" in FORBIDDEN_CUSTOM_PATHS
    assert "/etc/pon/" not in FORBIDDEN_CUSTOM_PATHS

    board_yaml = tmp_path / "board.yaml"
    board_yaml.write_text(
        """
id: test_board
vendor: Test
model: Model
target: { family: airoha, subtarget: an7581, arch: arm64 }
boot:
  kernel_loadaddr: "0x8c000000"
  dtb: test.dtb
  max_fit_size_mib: 58
  max_uncompressed_kernel_mib: 36
capabilities:
  - leaf
  - base
""",
        encoding="utf-8",
    )
    feats = {
        "base": FeatureSpec(id="base", description="base", packages=["pkg-base"]),
        "mid": FeatureSpec(
            id="mid", description="mid", packages=["pkg-mid"], requires=["base"]
        ),
        "leaf": FeatureSpec(
            id="leaf", description="leaf", packages=["pkg-leaf"], requires=["mid"]
        ),
    }
    resolved = resolve_board(tmp_path, board_yaml, feats)
    assert resolved.capabilities == ["base", "mid", "leaf"]
    assert resolved.packages == ["pkg-base", "pkg-mid", "pkg-leaf"]

    missing_feats = {
        "base": FeatureSpec(id="base", description="", packages=[]),
        "leaf": FeatureSpec(
            id="leaf", description="leaf", packages=[], requires=["nonexistent"]
        ),
    }
    with pytest.raises(ValueError, match="requires unknown feature: nonexistent"):
        resolve_board(tmp_path, board_yaml, missing_feats)

    cyclic_feats = {
        "base": FeatureSpec(id="base", description="", packages=[], requires=["leaf"]),
        "leaf": FeatureSpec(id="leaf", description="", packages=[], requires=["mid"]),
        "mid": FeatureSpec(id="mid", description="", packages=[], requires=["base"]),
    }
    with pytest.raises(ValueError, match="Circular feature requires"):
        resolve_board(tmp_path, board_yaml, cyclic_feats)
