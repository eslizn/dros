"""Automated tests for Bifrost OS configuration resolution, matrix planning, and FIT gates."""

from __future__ import annotations

import shutil
from pathlib import Path

import pytest
import yaml

from bifrost_build.fit_image import MIB, render_its, verify_image_gates
from bifrost_build.loader import (
    build_matrix_plan,
    load_all_boards,
    validate_repo,
)
from bifrost_build.sync import build_upstream_status, parse_upstream_commit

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
    assert len(plan["image_jobs"]) == 6

    # Copy minimal repo layout and enable next-lts to verify 2x6 expansion.
    repo_copy = tmp_path / "bifrost"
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
    assert len(expanded["image_jobs"]) == 12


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
        assert f"load = <{addr}>;" in text
        assert f"entry = <{addr}>;" in text


def test_upstream_status_and_provenance_parser(tmp_path: Path) -> None:
    status = build_upstream_status(REPO_ROOT)
    names = {item["name"] for item in status["upstreams"]}
    expected = {
        "linux-6.18",
        "ponwrt",
        "openwrt-pon-drivers",
        "openwrt-pon-userspace",
        "airoha-mt76",
    }
    assert expected <= names
    assert "targets/airoha/an7581/patches/6.18" in status["patch_queues"]

    patch_file = tmp_path / "001-test.patch"
    patch_file.write_text(
        "From: Dev <dev@example.com>\n"
        "X-Upstream-Commit: deadbeef12345678\n\n"
        "diff --git a/a b/a\n",
        encoding="utf-8",
    )
    assert parse_upstream_commit(patch_file) == "deadbeef12345678"
