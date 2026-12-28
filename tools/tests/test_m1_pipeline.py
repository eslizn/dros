"""Unit and integration tests for Bifrost OS M1 pipeline modules and CLI wiring."""

from __future__ import annotations

import hashlib
import subprocess
from pathlib import Path
from typing import Any
from unittest.mock import patch

import pytest

from bifrost_build import cli
from bifrost_build.fit_image import FIT_ALIGN_BYTES, MIB, pack_fit_image
from bifrost_build.kernel import (
    _assert_kconfig_invariants,
    _parse_kconfig,
    apply_patch_queue,
    validate_dtb,
)
from bifrost_build.loader import load_all_boards
from bifrost_build.packages_deb import build_fit_ubi_upgrade_deb, build_initramfs_overlay_ubi_deb
from bifrost_build.rootfs import (
    _load_suite_yaml,
    _render_customize_script,
    _render_setup_hook,
    select_board_packages,
)
from bifrost_build.sync import (
    _extract_header,
    _sha256_file,
    _touched_paths,
    verify_patch_queue_clean,
)

REPO_ROOT = Path(__file__).resolve().parents[2]


def _make_git_repo_with_file(repo: Path, rel: str, content: str) -> str:
    target = repo / rel
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(content, encoding="utf-8")
    subprocess.run(["git", "-C", str(repo), "init", "-q"], check=True)
    subprocess.run(["git", "-C", str(repo), "config", "user.email", "test@example.com"], check=True)
    subprocess.run(["git", "-C", str(repo), "config", "user.name", "Test"], check=True)
    subprocess.run(["git", "-C", str(repo), "add", "."], check=True)
    subprocess.run(["git", "-C", str(repo), "commit", "-q", "-m", "base"], check=True)
    res = subprocess.run(
        ["git", "-C", str(repo), "rev-parse", "HEAD"],
        check=True,
        capture_output=True,
        text=True,
    )
    return res.stdout.strip()


def _make_fake_deb(path: Path, pkg_name: str, version: str = "1.0-1", arch: str = "arm64") -> Path:
    stage = path.parent / f".stage-{pkg_name}"
    debian = stage / "DEBIAN"
    debian.mkdir(parents=True, exist_ok=True)
    (debian / "control").write_text(
        f"Package: {pkg_name}\n"
        f"Version: {version}\n"
        f"Architecture: {arch}\n"
        "Maintainer: Test <test@example.com>\n"
        "Description: Synthetic test package\n",
        encoding="utf-8",
    )
    subprocess.run(
        ["dpkg-deb", "--root-owner-group", "--build", str(stage), str(path)],
        check=True,
        capture_output=True,
    )
    return path


def test_cli_parses_all_m1_subcommands() -> None:
    parser = cli.build_parser()

    ns = parser.parse_args(["upstream", "fetch", "--no-firmware", "--json"])
    assert ns.command == "upstream"
    assert ns.upstream_cmd == "fetch"
    assert ns.no_firmware is True
    assert ns.json is True

    ns = parser.parse_args(["upstream", "sync-ponwrt", "--kernel-stream", "6.18"])
    assert ns.upstream_cmd == "sync-ponwrt"
    assert ns.kernel_stream == "6.18"

    ns = parser.parse_args(
        ["upstream", "verify-patches", "--target", "airoha/an7581", "--kernel-stream", "6.18"]
    )
    assert ns.upstream_cmd == "verify-patches"
    assert ns.target == "airoha/an7581"

    ns = parser.parse_args(["build", "kernel", "--jobs", "2", "--force"])
    assert ns.command == "build"
    assert ns.build_cmd == "kernel"
    assert ns.jobs == 2
    assert ns.force is True

    ns = parser.parse_args(["build", "packages", "--json"])
    assert ns.build_cmd == "packages"
    assert ns.json is True

    ns = parser.parse_args(
        [
            "build",
            "image",
            "--board",
            "fiberhome_hg5382a",
            "--suite",
            "trixie",
            "--no-sudo",
        ]
    )
    assert ns.build_cmd == "image"
    assert ns.board == "fiberhome_hg5382a"
    assert ns.suite == "trixie"
    assert ns.no_sudo is True


def test_cli_dispatch_invokes_module_apis(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    fake_fetched = {"ponwrt": tmp_path / "ponwrt"}
    with patch("bifrost_build.cli.fetch_upstreams", return_value=fake_fetched) as mock_fetch:
        rc = cli.main(
            [
                "--repo-root",
                str(REPO_ROOT),
                "upstream",
                "fetch",
                "--cache-dir",
                str(tmp_path),
                "--no-firmware",
                "--json",
            ]
        )
    assert rc == 0
    mock_fetch.assert_called_once_with(
        REPO_ROOT.resolve(),
        cache_dir=tmp_path,
        include_firmware=False,
    )
    assert str(tmp_path / "ponwrt") in capsys.readouterr().out

    with patch(
        "bifrost_build.cli.build_userspace_packages",
        return_value=[tmp_path / "pkg.deb"],
    ) as mock_pkgs:
        rc = cli.main(
            [
                "--repo-root",
                str(REPO_ROOT),
                "build",
                "packages",
                "--out-dir",
                str(tmp_path),
                "--json",
            ]
        )
    assert rc == 0
    mock_pkgs.assert_called_once_with(REPO_ROOT.resolve(), out_dir=tmp_path)
    assert "pkg.deb" in capsys.readouterr().out


def test_sync_helpers_and_zero_fuzz_verification(tmp_path: Path) -> None:
    raw_patch = (
        "From: Dev <dev@example.com>\n"
        "Subject: [PATCH] demo\n\n"
        "---\n"
        "diff --git a/hello.txt b/hello.txt\n"
        "--- a/hello.txt\n"
        "+++ b/hello.txt\n"
        "@@ -1,3 +1,3 @@\n"
        " line1\n"
        "-line2\n"
        "+line2-patched\n"
        " line3\n"
    )
    hdr = _extract_header(raw_patch, "abc1234567890", "target/linux/airoha/demo.patch")
    assert "X-Upstream-Source: pbs05/ponwrt" in hdr
    assert "X-Upstream-Commit: abc1234567890" in hdr
    assert _touched_paths(raw_patch) == ["hello.txt"]

    sample_file = tmp_path / "data.bin"
    sample_file.write_bytes(b"bifrost")
    assert _sha256_file(sample_file) == hashlib.sha256(b"bifrost").hexdigest()

    tree = tmp_path / "kernel"
    base_ref = _make_git_repo_with_file(tree, "hello.txt", "line1\nline2\nline3\n")

    patch_root = tmp_path / "patches"
    layer0 = patch_root / "00-mainline-backports"
    layer0.mkdir(parents=True)
    (layer0 / "001-exact.patch").write_text(raw_patch, encoding="utf-8")

    ok = verify_patch_queue_clean(tree, patch_root, base_ref=base_ref)
    assert ok == [{"layer": "00-mainline-backports", "patch": "001-exact.patch", "status": "ok"}]

    # Offset patch must be rejected by zero-fuzz/zero-offset verification.
    tree_offset = tmp_path / "kernel-offset"
    base_offset = _make_git_repo_with_file(
        tree_offset, "hello.txt", "preamble\nline1\nline2\nline3\n"
    )
    with pytest.raises(RuntimeError, match="Zero-fuzz/zero-offset|check failed"):
        verify_patch_queue_clean(tree_offset, patch_root, base_ref=base_offset)


def test_kernel_kconfig_invariants_and_patch_ordering(tmp_path: Path) -> None:
    good_lines = [
        "CONFIG_ARCH_AIROHA=y",
        "CONFIG_MTD_UBI_BLOCK=y",
        "CONFIG_BLK_DEV_LOOP=y",
        "CONFIG_SQUASHFS_XZ=y",
        "CONFIG_UBIFS_FS_ZSTD=y",
        "CONFIG_OVERLAY_FS=y",
        "CONFIG_NET_AIROHA=y",
        "CONFIG_NET_AIROHA_NPU=y",
        "CONFIG_NET_AIROHA_SOC_WED=y",
        "CONFIG_NET_MEDIATEK_WED_COMMON=y",
        "CONFIG_PCS_AIROHA_AN7581=y",
        "CONFIG_NFT_FLOW_OFFLOAD=y",
        "CONFIG_MTD_NAND_NANDSIM=m",
        "CONFIG_DEBUG_INFO_NONE=y",
        "# CONFIG_CRYPTO_DEV_SAFEXCEL is not set",
    ]
    cfg_path = tmp_path / "good.config"
    cfg_path.write_text("\n".join(good_lines) + "\n", encoding="utf-8")
    parsed = _parse_kconfig(cfg_path)
    assert parsed["CONFIG_CRYPTO_DEV_SAFEXCEL"] == "n"
    _assert_kconfig_invariants(cfg_path)

    bad_safexcel = tmp_path / "bad-safexcel.config"
    bad_safexcel.write_text(
        "\n".join(good_lines[:-1] + ["CONFIG_CRYPTO_DEV_SAFEXCEL=y"]) + "\n",
        encoding="utf-8",
    )
    with pytest.raises(RuntimeError, match="SAFEXCEL"):
        _assert_kconfig_invariants(bad_safexcel)

    bad_debug = tmp_path / "bad-debug.config"
    bad_debug.write_text(
        "\n".join(line for line in good_lines if "DEBUG_INFO_NONE" not in line) + "\n",
        encoding="utf-8",
    )
    with pytest.raises(RuntimeError, match="DEBUG_INFO_NONE"):
        _assert_kconfig_invariants(bad_debug)

    src = tmp_path / "src"
    src.mkdir()
    (src / "order.txt").write_text("v0\n", encoding="utf-8")
    patches = tmp_path / "q"
    (patches / "00-mainline-backports").mkdir(parents=True)
    (patches / "10-upstream-ponwrt").mkdir(parents=True)
    (patches / "20-custom").mkdir(parents=True)
    (patches / "00-mainline-backports" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v0\n+v1\n",
        encoding="utf-8",
    )
    (patches / "10-upstream-ponwrt" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v1\n+v2\n",
        encoding="utf-8",
    )
    (patches / "20-custom" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v2\n+v3\n",
        encoding="utf-8",
    )
    assert apply_patch_queue(src, patches) == 3
    assert (src / "order.txt").read_text(encoding="utf-8") == "v3\n"


def test_validate_dtb_against_built_artifacts() -> None:
    dtb = REPO_ROOT / "build" / "kernel" / "artifacts" / "an7581-fiberhome-hg5382a.dtb"
    if not dtb.is_file():
        pytest.skip("Kernel DTB artifact not yet built")
    compat = validate_dtb(dtb)
    assert "fiberhome,hg5382a" in compat


def test_script_deb_builders_produce_valid_debs(tmp_path: Path) -> None:
    overlay_deb = build_initramfs_overlay_ubi_deb(REPO_ROOT, out_dir=tmp_path)
    upgrade_deb = build_fit_ubi_upgrade_deb(REPO_ROOT, out_dir=tmp_path)

    for deb, pkg_name, expected_member in (
        (overlay_deb, "initramfs-overlay-ubi", "scripts/bifrost-ubi"),
        (upgrade_deb, "fit-ubi-upgrade", "usr/sbin/fit-sysupgrade"),
    ):
        assert deb.is_file()
        pkg = subprocess.run(
            ["dpkg-deb", "-f", str(deb), "Package"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        assert pkg == pkg_name
        contents = subprocess.run(
            ["dpkg-deb", "-c", str(deb)],
            check=True,
            capture_output=True,
            text=True,
        ).stdout
        assert expected_member in contents


def test_rootfs_package_selection_and_hooks(tmp_path: Path) -> None:
    boards = load_all_boards(REPO_ROOT)
    suite_cfg = _load_suite_yaml(REPO_ROOT, "trixie")
    k_debs = tmp_path / "k"
    u_debs = tmp_path / "u"
    k_debs.mkdir()
    u_debs.mkdir()

    _make_fake_deb(
        k_debs / "linux-image-6.18.67-bifrost-an7581.deb",
        "linux-image-6.18.67-bifrost-an7581",
    )
    _make_fake_deb(k_debs / "airoha-pon-modules.deb", "airoha-pon-modules")
    _make_fake_deb(k_debs / "airoha-mt76-modules.deb", "airoha-mt76-modules")
    _make_fake_deb(
        k_debs / "airoha-en7581-npu-firmware.deb",
        "airoha-en7581-npu-firmware",
        arch="all",
    )
    _make_fake_deb(
        k_debs / "airoha-en7581-mt7916-npu-firmware.deb",
        "airoha-en7581-mt7916-npu-firmware",
        arch="all",
    )
    _make_fake_deb(u_debs / "airoha-pon-userspace.deb", "airoha-pon-userspace")
    _make_fake_deb(u_debs / "initramfs-overlay-ubi.deb", "initramfs-overlay-ubi", arch="all")
    _make_fake_deb(u_debs / "fit-ubi-upgrade.deb", "fit-ubi-upgrade", arch="all")

    apt_wired, local_wired, krel = select_board_packages(
        boards["fiberhome_hg5382a"],
        suite_cfg,
        kernel_deb_dir=k_debs,
        userspace_deb_dir=u_debs,
        kernel_stream="6.18",
        include_sudo=True,
    )
    assert krel == "6.18.67-bifrost-an7581"
    local_wired_names = {p.name for p in local_wired}
    assert "airoha-en7581-npu-firmware.deb" in local_wired_names
    assert "airoha-en7581-mt7916-npu-firmware.deb" not in local_wired_names
    assert "airoha-mt76-modules.deb" not in local_wired_names
    assert "hostapd" not in apt_wired
    assert "systemd-resolved" not in apt_wired
    assert "perl" not in apt_wired

    apt_wifi, local_wifi, _ = select_board_packages(
        boards["fiberhome_hg5585f-ct"],
        suite_cfg,
        kernel_deb_dir=k_debs,
        userspace_deb_dir=u_debs,
        kernel_stream="6.18",
        include_sudo=True,
    )
    local_wifi_names = {p.name for p in local_wifi}
    assert "airoha-en7581-mt7916-npu-firmware.deb" in local_wifi_names
    assert "airoha-en7581-npu-firmware.deb" not in local_wifi_names
    assert "airoha-mt76-modules.deb" in local_wifi_names
    assert "hostapd" in apt_wifi

    setup_hook = _render_setup_hook(REPO_ROOT)
    for snippet in ("01nodoc", "01norecommends", "02compress-indexes"):
        assert snippet in setup_hook

    cust_wifi = _render_customize_script(
        REPO_ROOT,
        boards["fiberhome_hg5585f-ct"],
        kernel_release=krel,
        image_id="trixie-6.18-hg5585f-ct-test",
        hostname="fiberhome-hg5585f-ct",
        local_debs=local_wifi,
        extracted_initramfs=tmp_path / "initrd.cpio.xz",
        ssh_authorized_keys="ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest user@host",
    )
    assert cust_wifi.index("dpkg -i /tmp/bifrost-debs/*.deb") < cust_wifi.index("00-hold-kernel")
    assert "mt7916_wa.bin" in cust_wifi
    assert "PasswordAuthentication no" in cust_wifi

    cust_pw = _render_customize_script(
        REPO_ROOT,
        boards["fiberhome_hg5382a"],
        kernel_release=krel,
        image_id="trixie-6.18-hg5382a-test",
        hostname="fiberhome-hg5382a",
        local_debs=local_wired,
        extracted_initramfs=tmp_path / "initrd.cpio.xz",
        ssh_authorized_keys="",
    )
    assert "chage -d 0 admin" in cust_pw


def test_pack_fit_image_alignment_and_gates(tmp_path: Path) -> None:
    boards = load_all_boards(REPO_ROOT)
    board_5382 = boards["fiberhome_hg5382a"]
    board_5585 = boards["fiberhome_hg5585f-ct"]

    raw_kernel = tmp_path / "Image"
    raw_kernel.write_bytes(b"\x00" * 4096)
    gz_kernel = tmp_path / "Image.gz"
    gz_kernel.write_bytes(b"\x1f\x8b" + b"\x00" * 2046)
    initramfs = tmp_path / "initramfs.cpio.xz"
    initramfs.write_bytes(b"\xfd7zXZ" + b"\x00" * 1024)
    rootfs = tmp_path / "rootfs.squashfs"
    rootfs.write_bytes(b"hsqs" + b"\x01" * 5000)

    dtb_5382 = REPO_ROOT / "build" / "kernel" / "artifacts" / board_5382.dtb
    dtb_5585 = REPO_ROOT / "build" / "kernel" / "artifacts" / board_5585.dtb
    if not (dtb_5382.is_file() and dtb_5585.is_file()):
        pytest.skip("DTB artifacts not yet built")

    for board, dtb, expected_load in (
        (board_5382, dtb_5382, "0x8c000000"),
        (board_5585, dtb_5585, "0x8a000000"),
    ):
        out_itb = tmp_path / f"{board.id}.itb"
        res = pack_fit_image(
            board,
            kernel_gz_path=gz_kernel,
            raw_kernel_path=raw_kernel,
            dtb_path=dtb,
            initramfs_path=initramfs,
            rootfs_squashfs_path=rootfs,
            output_itb=out_itb,
            stage_dir=tmp_path / f"stage-{board.id}",
        )
        assert res.rootfs_offset % FIT_ALIGN_BYTES == 0
        assert res.rootfs_size % FIT_ALIGN_BYTES == 0
        load = subprocess.run(
            ["fdtget", "-t", "x", str(out_itb), "/images/kernel-1", "load"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        assert int(load, 16) == int(expected_load, 16)

    oversized_kernel = tmp_path / "Image-huge"
    oversized_kernel.write_bytes(b"\x00" * (37 * MIB))
    with pytest.raises(ValueError, match="36 MiB"):
        pack_fit_image(
            board_5382,
            kernel_gz_path=gz_kernel,
            raw_kernel_path=oversized_kernel,
            dtb_path=dtb_5382,
            initramfs_path=initramfs,
            rootfs_squashfs_path=rootfs,
            output_itb=tmp_path / "too-big.itb",
            stage_dir=tmp_path / "stage-big",
        )


def test_workflow_yaml_syntax_and_no_invalid_inputs_expressions() -> None:
    import yaml

    wf_dir = REPO_ROOT / ".github" / "workflows"
    files = sorted(wf_dir.glob("*.yml"))
    assert files, "No workflow YAML files found"
    for wf in files:
        text = wf.read_text(encoding="utf-8")
        data: dict[str, Any] = yaml.safe_load(text)
        assert isinstance(data, dict)
        for job_name, job in (data.get("jobs") or {}).items():
            cond = str(job.get("if", ""))
            assert "github.event.inputs." in cond or "inputs." not in cond, (
                f"{wf.name}:{job_name} uses invalid job-level inputs.* expression: {cond}"
            )


def test_verify_qemu_cli_parsing_and_dispatch(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    parser = cli.build_parser()
    ns = parser.parse_args(
        [
            "verify",
            "qemu",
            "--image",
            "out/test.itb",
            "--kernel",
            "build/Image",
            "--no-upgrade-test",
            "--timeout",
            "180",
            "--json",
        ]
    )
    assert ns.command == "verify"
    assert ns.verify_cmd == "qemu"
    assert ns.image == "out/test.itb"
    assert ns.kernel == "build/Image"
    assert ns.no_upgrade_test is True
    assert ns.timeout == 180
    assert ns.json is True

    fake_res = {
        "image": str(tmp_path / "test.itb"),
        "log_path": str(tmp_path / "qemu.log"),
        "test_upgrade": False,
        "checks": {"pid1": "systemd"},
    }
    with patch("bifrost_build.cli.run_qemu_acceptance", return_value=fake_res) as mock_run:
        rc = cli.main(
            [
                "verify",
                "qemu",
                "--image",
                str(tmp_path / "test.itb"),
                "--no-upgrade-test",
                "--json",
            ]
        )
    assert rc == 0
    mock_run.assert_called_once_with(
        tmp_path / "test.itb",
        kernel_image=None,
        initramfs_path=None,
        test_upgrade=False,
        timeout_sec=240,
        work_dir=None,
    )
    assert "systemd" in capsys.readouterr().out


def test_overlay_hook_strips_hwdb_and_copies_ubirmvol() -> None:
    hook = (REPO_ROOT / "packages/initramfs-overlay-ubi/hooks/overlay-ubi").read_text(
        encoding="utf-8"
    )
    assert 'PREREQ="udev"' in hook
    assert "ubirmvol" in hook
    assert "udevadm" in hook
    assert 'rm -f "${DESTDIR}/sbin/${tool}" "${DESTDIR}/usr/sbin/${tool}"' in hook
    assert "hwdb.bin" in hook

    overlay_script = (
        REPO_ROOT / "packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi"
    ).read_text(encoding="utf-8")
    assert "ubi_has_staging_reserve()" in overlay_script
    assert "ubirmvol /dev/ubi0 -N rootfs_data" in overlay_script
    assert "overlay_dir_is_empty()" in overlay_script
    assert "stream_fit_to_ubi()" in overlay_script
    assert "retry_ubi_cmd()" in overlay_script
    assert "bifrost.nandsim_uboot_full_data" in overlay_script


def test_fit_sysupgrade_supports_rollback_and_udev_settle() -> None:
    script = (REPO_ROOT / "packages/fit-ubi-upgrade/sbin/fit-sysupgrade").read_text(
        encoding="utf-8"
    )
    assert "--rollback" in script
    assert "do_rollback()" in script
    assert "retry_ubi_cmd()" in script
    assert "ubirename /dev/ubi0 fit fit.old fit.old fit" in script
    assert "udevadm settle" in script
    assert "fit-sysupgrade -n" in script
