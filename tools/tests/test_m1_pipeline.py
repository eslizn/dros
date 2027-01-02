"""Unit and integration tests for DROS M1 pipeline modules and CLI wiring."""

from __future__ import annotations

import hashlib
import subprocess
from pathlib import Path
from typing import Any
from unittest.mock import patch

import pytest

from dros_build import cli
from dros_build.fit_image import FIT_ALIGN_BYTES, MIB, pack_fit_image
from dros_build.kernel import (
    _assert_kconfig_invariants,
    _parse_kconfig,
    _unused_defconfig_disables,
    apply_patch_queue,
    validate_dtb,
)
from dros_build.loader import load_all_boards, validate_repo
from dros_build.packages_deb import build_fit_ubi_upgrade_deb, build_initramfs_overlay_ubi_deb
from dros_build.rootfs import (
    _load_suite_yaml,
    _render_customize_script,
    _render_setup_hook,
    select_board_packages,
)
from dros_build.sync import (
    _extract_header,
    _sha256_file,
    _touched_paths,
    configure_kernel_tracking,
    select_target_kernel_release,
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

    ns = parser.parse_args(["upstream", "sync-openwrt", "--kernel-stream", "6.18"])
    assert ns.upstream_cmd == "sync-openwrt"
    assert ns.kernel_stream == "6.18"

    ns = parser.parse_args(
        ["upstream", "verify-patches", "--target", "airoha/an7581", "--kernel-stream", "6.18"]
    )
    assert ns.upstream_cmd == "verify-patches"
    assert ns.target == "airoha/an7581"

    ns = parser.parse_args(["upstream", "check", "--channel", "latest-lts", "--no-git-remotes"])
    assert ns.upstream_cmd == "check"
    assert ns.channel == "latest-lts"
    assert ns.no_git_remotes is True

    ns = parser.parse_args(
        ["upstream", "configure", "--channel", "pinned-lts", "--stream", "6.18", "--sync-lock"]
    )
    assert ns.upstream_cmd == "configure"
    assert ns.channel == "pinned-lts"
    assert ns.stream == "6.18"
    assert ns.sync_lock is True

    ns = parser.parse_args(["build", "kernel", "--jobs", "2", "--force"])
    assert ns.command == "build"
    assert ns.build_cmd == "kernel"
    assert ns.kernel_version is None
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
            "bookworm",
            "--no-sudo",
        ]
    )
    assert ns.build_cmd == "image"
    assert ns.board == "fiberhome_hg5382a"
    assert ns.suite == "bookworm"
    assert ns.no_sudo is True


def test_cli_dispatch_invokes_module_apis(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    fake_fetched = {"airoha-mt76": tmp_path / "airoha-mt76"}
    with patch("dros_build.cli.fetch_upstreams", return_value=fake_fetched) as mock_fetch:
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
    assert str(tmp_path / "airoha-mt76") in capsys.readouterr().out

    with patch(
        "dros_build.cli.build_userspace_packages",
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
    assert "X-Upstream-Source: openwrt/openwrt" in hdr
    assert "X-Upstream-Commit: abc1234567890" in hdr
    assert _touched_paths(raw_patch) == ["hello.txt"]

    sample_file = tmp_path / "data.bin"
    sample_file.write_bytes(b"dros")
    assert _sha256_file(sample_file) == hashlib.sha256(b"dros").hexdigest()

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
        "CONFIG_NFT_FIB_INET=y",
        "CONFIG_WIREGUARD=m",
        "CONFIG_USB_RTL8152=m",
        "CONFIG_USB_NET_CDCETHER=m",
        "CONFIG_USB_NET_CDC_NCM=m",
        "CONFIG_USB_NET_RNDIS_HOST=m",
        "CONFIG_NTFS3_FS=m",
        "CONFIG_MTD_NAND_NANDSIM=m",
        "CONFIG_THERMAL=y",
        "CONFIG_AIROHA_THERMAL=y",
        "CONFIG_HWMON=y",
        "CONFIG_THERMAL_HWMON=y",
        "CONFIG_INPUT_EVDEV=y",
        "CONFIG_KEYBOARD_GPIO=y",
        "CONFIG_LEDS_GPIO=y",
        "CONFIG_LEDS_TRIGGER_TIMER=y",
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

    bad_hwmon = tmp_path / "bad-hwmon.config"
    bad_hwmon.write_text(
        "\n".join(line for line in good_lines if not line.startswith("CONFIG_HWMON=")) + "\n",
        encoding="utf-8",
    )
    with pytest.raises(RuntimeError, match="CONFIG_HWMON"):
        _assert_kconfig_invariants(bad_hwmon)

    src = tmp_path / "src"
    src.mkdir()
    (src / "order.txt").write_text("v0\n", encoding="utf-8")
    patches = tmp_path / "q"
    (patches / "00-mainline-backports").mkdir(parents=True)
    (patches / "10-openwrt-bsp").mkdir(parents=True)
    (patches / "20-custom").mkdir(parents=True)
    (patches / "00-mainline-backports" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v0\n+v1\n",
        encoding="utf-8",
    )
    (patches / "10-openwrt-bsp" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v1\n+v2\n",
        encoding="utf-8",
    )
    (patches / "20-custom" / "001.patch").write_text(
        "--- a/order.txt\n+++ b/order.txt\n@@ -1 +1 @@\n-v2\n+v3\n",
        encoding="utf-8",
    )
    assert apply_patch_queue(src, patches) == 3
    assert (src / "order.txt").read_text(encoding="utf-8") == "v3\n"


def test_unused_defconfig_disables_hwmon_and_sensors_pruning(tmp_path: Path) -> None:
    cfg = tmp_path / "defconfig.config"
    cfg.write_text(
        "\n".join(
            [
                "CONFIG_HWMON=y",
                "CONFIG_THERMAL_HWMON=y",
                "CONFIG_SENSORS_ARM_SCMI=y",
                "CONFIG_SENSORS_LM75=m",
                "CONFIG_SENSORS_CUSTOM=m",
            ]
        )
        + "\n",
        encoding="utf-8",
    )
    disables = _unused_defconfig_disables(cfg, keep_symbols={"CONFIG_SENSORS_CUSTOM"})
    assert "# CONFIG_HWMON is not set" not in disables
    assert "# CONFIG_THERMAL_HWMON is not set" not in disables
    assert "# CONFIG_SENSORS_ARM_SCMI is not set" in disables
    assert "# CONFIG_SENSORS_LM75 is not set" in disables
    assert "# CONFIG_SENSORS_CUSTOM is not set" not in disables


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
        (overlay_deb, "initramfs-overlay-ubi", "scripts/dros-ubi"),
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
    suite_cfg = _load_suite_yaml(REPO_ROOT, "bookworm")
    k_debs = tmp_path / "k"
    u_debs = tmp_path / "u"
    k_debs.mkdir()
    u_debs.mkdir()

    _make_fake_deb(
        k_debs / "linux-image-6.18.67-dros-an7581.deb",
        "linux-image-6.18.67-dros-an7581",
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
    _make_fake_deb(u_debs / "pon-userspace.deb", "pon-userspace")
    _make_fake_deb(u_debs / "router-buttons.deb", "router-buttons")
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
    assert krel == "6.18.67-dros-an7581"
    local_wired_names = {p.name for p in local_wired}
    assert "router-buttons.deb" in local_wired_names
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
    assert "router-buttons.deb" in local_wifi_names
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
        image_id="bookworm-6.18-hg5585f-ct-test",
        hostname="fiberhome-hg5585f-ct",
        local_debs=local_wifi,
        extracted_initramfs=tmp_path / "initrd.cpio.xz",
        ssh_authorized_keys="ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAItest user@host",
    )
    assert cust_wifi.index("dpkg -i /tmp/dros-debs/*.deb") < cust_wifi.index("00-hold-kernel")
    assert "router-buttons.service" in cust_wifi
    assert "mt7916_wa.bin" in cust_wifi
    assert "PasswordAuthentication no" in cust_wifi

    cust_pw = _render_customize_script(
        REPO_ROOT,
        boards["fiberhome_hg5382a"],
        kernel_release=krel,
        image_id="bookworm-6.18-hg5382a-test",
        hostname="fiberhome-hg5382a",
        local_debs=local_wired,
        extracted_initramfs=tmp_path / "initrd.cpio.xz",
        ssh_authorized_keys="",
    )
    assert "chage -d 0 root" in cust_pw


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
        loadables = subprocess.run(
            ["fdtget", str(out_itb), "/configurations/config-1", "loadables"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
        assert loadables == "rootfs"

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
    import re

    import yaml

    min_node24_major = {
        "actions/checkout": 5,
        "actions/setup-python": 6,
        "actions/cache": 5,
        "actions/upload-artifact": 6,
        "actions/download-artifact": 7,
    }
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
            for step in job.get("steps") or []:
                uses = str(step.get("uses", ""))
                if "@" not in uses:
                    continue
                action, ref = uses.rsplit("@", 1)
                if action in min_node24_major:
                    m = re.fullmatch(r"v(\d+)(?:\.\d+)*", ref)
                    assert m is not None, f"{wf.name}:{job_name} unexpected ref for {uses}"
                    major = int(m.group(1))
                    required = min_node24_major[action]
                    assert major >= required, (
                        f"{wf.name}:{job_name} uses {uses} (< v{required}, not native Node 24)"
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
    with patch("dros_build.cli.run_qemu_acceptance", return_value=fake_res) as mock_run:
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
    assert "en7581_*npu*.bin" in hook
    assert "copy_file firmware" in hook

    overlay_script = (
        REPO_ROOT / "packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi"
    ).read_text(encoding="utf-8")
    assert "wait_for_ubi_vol()" in overlay_script
    assert "ubi_has_staging_reserve()" in overlay_script
    assert "ubirmvol /dev/ubi0 -N rootfs_data" in overlay_script
    assert "overlay_dir_is_empty()" in overlay_script
    assert "stream_fit_to_ubi()" in overlay_script
    assert "retry_ubi_cmd()" in overlay_script
    assert "dros.nandsim_uboot_full_data" in overlay_script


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


_SAMPLE_RELEASES = {
    "latest_stable": {"version": "7.4"},
    "releases": [
        {
            "moniker": "mainline",
            "version": "7.4",
            "released": {"isodate": "2026-12-20"},
            "eol": None,
            "source": "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.4.tar.xz",
        },
        {
            "moniker": "stable",
            "version": "7.3.11",
            "released": {"isodate": "2026-12-23"},
            "eol": None,
            "source": "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.11.tar.xz",
        },
        {
            "moniker": "longterm",
            "version": "6.18.71",
            "released": {"isodate": "2026-12-23"},
            "eol": None,
            "source": "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.71.tar.xz",
        },
        {
            "moniker": "longterm",
            "version": "6.12.123",
            "released": {"isodate": "2026-12-19"},
            "eol": None,
            "source": "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.123.tar.xz",
        },
        {
            "moniker": "longterm",
            "version": "6.6.166",
            "released": {"isodate": "2026-12-19"},
            "eol": None,
            "source": "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.6.166.tar.xz",
        },
    ],
}


def test_select_target_kernel_release_channels() -> None:
    latest_lts = select_target_kernel_release(_SAMPLE_RELEASES, channel="latest-lts")
    assert latest_lts["version"] == "6.18.71"
    assert latest_lts["moniker"] == "longterm"
    ignored_vers = [item["version"] for item in latest_lts["ignored_newer_non_lts"]]
    assert "7.4" in ignored_vers
    assert "7.3.11" in ignored_vers

    pinned_lts = select_target_kernel_release(
        _SAMPLE_RELEASES, channel="pinned-lts", target_stream="6.12", min_series="6.12"
    )
    assert pinned_lts["version"] == "6.12.123"

    stable = select_target_kernel_release(_SAMPLE_RELEASES, channel="stable")
    assert stable["version"] == "7.3.11"

    mainline = select_target_kernel_release(_SAMPLE_RELEASES, channel="mainline")
    assert mainline["version"] == "7.4"

    pinned = select_target_kernel_release(
        _SAMPLE_RELEASES, channel="pinned", target_version="6.18.67"
    )
    assert pinned["version"] == "6.18.67"


def test_configure_kernel_tracking_and_validator(tmp_path: Path) -> None:
    import shutil

    import yaml

    repo_copy = tmp_path / "dros"
    shutil.copytree(
        REPO_ROOT,
        repo_copy,
        ignore=shutil.ignore_patterns(
            ".git", "__pycache__", "build", "out", ".pytest_cache", ".ruff_cache"
        ),
    )

    res = configure_kernel_tracking(
        repo_copy,
        channel="latest-lts",
        sync_lock=True,
        releases_payload=_SAMPLE_RELEASES,
        sha256_override="a" * 64,
    )
    assert res["synced_kernel"]["version"] == "6.18.71"
    assert validate_repo(repo_copy) == []

    # Reject non-longterm kernel-base while latest-lts policy is active.
    lock_path = repo_copy / "upstreams.lock.yaml"
    lock_data = yaml.safe_load(lock_path.read_text(encoding="utf-8"))
    lock_data["upstreams"]["linux-6.18"]["channel"] = "mainline"
    lock_path.write_text(yaml.safe_dump(lock_data, sort_keys=False), encoding="utf-8")
    errors = validate_repo(repo_copy)
    assert any("channel: longterm" in err for err in errors)


def test_linux_firmware_locked_with_sha256_in_upstreams(tmp_path: Path) -> None:
    import re

    from dros_build.loader import load_upstreams
    from dros_build.sync import LINUX_FIRMWARE_FILES, fetch_upstreams

    lock = load_upstreams(REPO_ROOT)
    fw = lock["upstreams"]["linux-firmware"]
    assert fw["version"] == "20261224"
    commit = fw["commit"]
    assert isinstance(commit, str) and re.fullmatch(r"[0-9a-f]{40}", commit)
    files_map = fw["files"]
    assert set(LINUX_FIRMWARE_FILES).issubset(files_map.keys())
    for digest in files_map.values():
        assert isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{64}", digest)

    dl_calls: list[tuple[str, Path, str | None]] = []

    def fake_download(url: str, dest: Path, expected_sha256: str | None = None) -> Path:
        dl_calls.append((url, dest, expected_sha256))
        return dest

    def fake_clone(name: str, url: str, rev: str, dest: Path) -> Path:
        return dest

    with (
        patch("dros_build.sync._download_file", side_effect=fake_download),
        patch("dros_build.sync._clone_pinned_git", side_effect=fake_clone),
    ):
        fetch_upstreams(REPO_ROOT, cache_dir=tmp_path, include_firmware=True)

    fw_calls = [call for call in dl_calls if "linux-firmware" in call[0]]
    assert len(fw_calls) == len(files_map)
    for url, dest, sha in fw_calls:
        rel = dest.relative_to(tmp_path / "linux-firmware").as_posix()
        assert url.endswith(f"/{rel}?id={commit}")
        assert sha == files_map[rel]


def test_docker_environment_files_and_root_nosudo_detection(tmp_path: Path) -> None:
    import os
    import shutil
    import stat

    from dros_build.fit_image import FitPackResult
    from dros_build.rootfs import build_board_image

    for rel in ("Dockerfile", ".dockerignore", "docker/entrypoint.sh", "tools/docker-build.sh"):
        assert (REPO_ROOT / rel).is_file(), f"Missing {rel}"

    for rel in ("docker/entrypoint.sh", "tools/docker-build.sh"):
        mode = (REPO_ROOT / rel).stat().st_mode
        assert bool(mode & stat.S_IXUSR), f"Expected {rel} to be executable"

    repo_copy = tmp_path / "repo"
    shutil.copytree(
        REPO_ROOT,
        repo_copy,
        ignore=shutil.ignore_patterns(
            ".git", "__pycache__", "build", "out", ".pytest_cache", ".ruff_cache"
        ),
    )
    k_art = tmp_path / "k_art"
    k_debs = tmp_path / "k_debs"
    u_debs = tmp_path / "u_debs"
    out_dir = tmp_path / "out"
    for d in (k_art, k_debs, u_debs, out_dir):
        d.mkdir()
    (k_art / "Image").write_bytes(b"img")
    (k_art / "Image.gz").write_bytes(b"gz")
    (k_art / "an7581-fiberhome-hg5382a.dtb").write_bytes(b"dtb")

    recorded_cmds: list[list[str]] = []

    def fake_run(cmd: list[str], **kwargs: Any) -> subprocess.CompletedProcess[str]:
        recorded_cmds.append(list(cmd))
        return subprocess.CompletedProcess(cmd, 0, "", "")

    fake_fit = FitPackResult(
        output_path=out_dir / "test.itb",
        fit_bytes=1024,
        raw_kernel_bytes=2048,
        rootfs_offset=4096,
        rootfs_size=4096,
        components={},
        its_path=tmp_path / "board.its",
    )

    with (
        patch("dros_build.rootfs.os.geteuid", return_value=0),
        patch("dros_build.rootfs.os.getuid", return_value=0),
        patch("dros_build.rootfs.os.getgid", return_value=0),
        patch(
            "dros_build.rootfs.select_board_packages",
            return_value=(["systemd"], [], "6.18.71-dros-an7581"),
        ),
        patch("dros_build.rootfs._recompress_initramfs_xz"),
        patch("dros_build.rootfs.pack_fit_image", return_value=fake_fit),
        patch("dros_build.rootfs.subprocess.run", side_effect=fake_run),
    ):
        build_board_image(
            repo_copy,
            "fiberhome_hg5382a",
            "bookworm",
            kernel_artifacts_dir=k_art,
            kernel_deb_dir=k_debs,
            userspace_deb_dir=u_debs,
            out_dir=out_dir,
            use_sudo=True,
        )

    assert recorded_cmds, "Expected subprocess commands to run"
    for cmd in recorded_cmds:
        assert os.path.basename(cmd[0]) != "sudo", f"Unexpected sudo call as root: {cmd}"


def test_direct_upstreams_internalized_tools_and_release_tag_check(tmp_path: Path) -> None:
    import re

    from dros_build.loader import load_upstreams
    from dros_build.sync import check_upstream_updates, fetch_upstreams

    lock = load_upstreams(REPO_ROOT)
    ups = lock["upstreams"]
    assert ups["linux-6.18"]["version"] == "6.18.71"
    assert ups["airoha-mt76"]["url"] == "https://github.com/openwrt/mt76.git"
    assert ups["airoha-mt76"]["commit"] == "467ae2e3f190baf737e15e318906da0dc7d0ab91"
    assert "openwrt" in ups
    for removed in (
        "ponwrt",
        "openwrt-pon-drivers",
        "openwrt-pon-userspace",
        "fiberhome-factory",
        "an758x-stock2ubi",
    ):
        assert removed not in ups
    assert ups["linux-firmware"]["tracking_mode"] == "release-tag"

    for script in ("tdma_length_guard.py", "pipeline_order.py", "tdma_enqueue_lock.py"):
        assert (REPO_ROOT / "packages" / "airoha-npu-firmware" / "tools" / script).is_file()
    for blob in ("en7581_MT7916_npu_data.bin", "en7581_MT7916_npu_rv32.bin"):
        assert (REPO_ROOT / "packages" / "airoha-npu-firmware" / "blobs" / blob).is_file()
    assert (REPO_ROOT / "packages" / "airoha-pon-modules" / "src" / "airoha-xpon" / "src").is_dir()
    assert (
        REPO_ROOT
        / "packages"
        / "airoha-pon-modules"
        / "firmware"
        / "airoha"
        / "en7572"
        / "A60993.elf.pm"
    ).is_file()

    mt76_patches = sorted(
        p.name for p in (REPO_ROOT / "packages" / "airoha-mt76-modules" / "patches").glob("*.patch")
    )
    assert len(mt76_patches) == 18
    assert mt76_patches[0].startswith("0101-")
    assert mt76_patches[-2].startswith("0117-")
    assert mt76_patches[-1] == "0200-linux-6.18-mac80211-compat.patch"

    cloned: list[str] = []
    downloaded: list[tuple[str, Path, str | None]] = []

    def fake_clone(name: str, url: str, rev: str, dest: Path) -> Path:
        cloned.append(name)
        return dest

    def fake_dl(url: str, dest: Path, expected_sha256: str | None = None) -> Path:
        downloaded.append((url, dest, expected_sha256))
        return dest

    with (
        patch("dros_build.sync._clone_pinned_git", side_effect=fake_clone),
        patch("dros_build.sync._download_file", side_effect=fake_dl),
    ):
        fetch_upstreams(REPO_ROOT, cache_dir=tmp_path, include_firmware=True)

    assert set(cloned) == {"airoha-mt76"}
    assert not [c for c in downloaded if c[1].parent.name == "ponwrt-firmware"]
    assert not [c for c in downloaded if "ponwrt" in c[0]]
    for _url, _dest, sha in downloaded:
        assert isinstance(sha, str) and re.fullmatch(r"[0-9a-f]{64}", sha)

    with (
        patch("dros_build.sync._ls_remote_head", return_value="deadbeef"),
        patch(
            "dros_build.sync._ls_remote_latest_tag",
            return_value=("20261224", "6569e83cfaab540272bc7ae4a28957a00e9f8d1a"),
        ),
    ):
        chk = check_upstream_updates(
            REPO_ROOT,
            releases_payload=_SAMPLE_RELEASES,
            check_git_remotes=True,
        )
    fw_entries = [g for g in chk["git_upstreams"] if g["name"] == "linux-firmware"]
    assert len(fw_entries) == 1
    assert fw_entries[0]["status"] == "up-to-date"
    assert fw_entries[0]["remote_tag"] == "20261224"
    assert chk["kernel_upstreams"][0]["update_available"] is False


def test_build_pon_userspace_deb_with_host_gcc(tmp_path: Path) -> None:
    import shutil

    from dros_build.packages_deb import build_pon_userspace_deb

    if not shutil.which("gcc") or not shutil.which("make"):
        pytest.skip("requires host gcc and make")

    out_deb = build_pon_userspace_deb(
        REPO_ROOT,
        out_dir=tmp_path / "debs",
        work_dir=tmp_path / "work",
        cc="gcc",
        strip="strip" if shutil.which("strip") else None,
    )
    assert out_deb.is_file()
    pkg = subprocess.run(
        ["dpkg-deb", "-f", str(out_deb), "Package"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    assert pkg == "pon-userspace"

    contents = subprocess.run(
        ["dpkg-deb", "-c", str(out_deb)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    for expected in (
        "./usr/sbin/pond",
        "./usr/sbin/ponctl",
        "./usr/bin/pondctl -> ../sbin/ponctl",
        "./etc/pon/pon.conf",
        "./lib/systemd/system/pond@.service",
    ):
        assert expected in contents
    assert "airoha-pond" not in contents
    assert "/etc/airoha-pon" not in contents

    from dros_build.packages_deb import verify_max_glibc_version

    for src_root in (
        REPO_ROOT / "packages" / "pon-userspace" / "src",
        REPO_ROOT / "packages" / "router-buttons" / "src",
    ):
        for c_file in src_root.rglob("*.c"):
            assert "_GNU_SOURCE" not in c_file.read_text(encoding="utf-8"), (
                f"_GNU_SOURCE risks GLIBC_2.38 __isoc23_* on Ubuntu 24.04: {c_file}"
            )

    fake_proc = subprocess.CompletedProcess(
        args=["readelf"],
        returncode=0,
        stdout="12: 00000000 0 FUNC GLOBAL DEFAULT UND __isoc23_strtoul@GLIBC_2.38 (3)\n",
        stderr="",
    )
    with patch("dros_build.packages_deb.subprocess.run", return_value=fake_proc):
        with pytest.raises(RuntimeError, match="GLIBC_2.38"):
            verify_max_glibc_version(tmp_path / "pond")

    zram_cfg = REPO_ROOT / "features" / "router-core" / "rootfs" / "etc" / "default" / "zramswap"
    assert zram_cfg.is_file()
    assert "ALGO=zstd" in zram_cfg.read_text(encoding="utf-8").splitlines()


def test_build_router_buttons_deb_with_host_gcc(tmp_path: Path) -> None:
    import shutil

    from dros_build.packages_deb import build_router_buttons_deb

    if not shutil.which("gcc") or not shutil.which("make"):
        pytest.skip("requires host gcc and make")

    out_deb = build_router_buttons_deb(
        REPO_ROOT,
        out_dir=tmp_path / "debs",
        work_dir=tmp_path / "work",
        cc="gcc",
        strip="strip" if shutil.which("strip") else None,
    )
    assert out_deb.is_file()
    pkg = subprocess.run(
        ["dpkg-deb", "-f", str(out_deb), "Package"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout.strip()
    assert pkg == "router-buttons"

    contents = subprocess.run(
        ["dpkg-deb", "-c", str(out_deb)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    assert "./usr/libexec/router-buttond" in contents
    assert "./lib/systemd/system/router-buttons.service" in contents
    assert "./usr/bin/" not in contents
    assert "./usr/sbin/" not in contents


def test_build_npu_firmware_debs_reads_internalized_blobs_and_verifies_sha(
    tmp_path: Path,
) -> None:
    import shutil

    from dros_build.kernel import build_npu_firmware_debs

    repo_copy = tmp_path / "repo"
    (repo_copy / "build/sources/linux-firmware/airoha").mkdir(parents=True)
    for fname in ("en7581_npu_data.bin", "en7581_npu_rv32.bin"):
        (repo_copy / "build/sources/linux-firmware/airoha" / fname).write_bytes(
            b"wired-" + fname.encode()
        )

    shutil.copytree(
        REPO_ROOT / "packages/airoha-npu-firmware",
        repo_copy / "packages/airoha-npu-firmware",
    )
    res = build_npu_firmware_debs(repo_copy, tmp_path / "out")
    mt = res["airoha-en7581-mt7916-npu-firmware"]
    assert mt["deb"].is_file()
    assert mt["stock_rv32_sha256"] != mt["hardened_rv32_sha256"]

    # Corrupting an internalized blob must fail SHA-256 verification before hardening runs.
    corrupt_blob = repo_copy / "packages/airoha-npu-firmware/blobs/en7581_MT7916_npu_data.bin"
    corrupt_blob.write_bytes(b"corrupted")
    with pytest.raises(ValueError, match="SHA-256 mismatch"):
        build_npu_firmware_debs(repo_copy, tmp_path / "out2")


def test_sync_openwrt_preserves_internalized_and_merges_interleaved(tmp_path: Path) -> None:
    import shutil

    from dros_build.sync import (
        parse_upstream_commit,
        parse_upstream_source,
        scan_patch_queue,
        sync_openwrt_patches_and_dts,
    )

    repo = tmp_path / "repo"
    repo.mkdir()
    for fname in ("upstreams.lock.yaml", "matrix.yaml"):
        shutil.copy2(REPO_ROOT / fname, repo / fname)

    dts_dir = repo / "targets/airoha/an7581/dts"
    dts_dir.mkdir(parents=True)
    (dts_dir / "internalized-dts.txt").write_text("an7581-custom.dts\n", encoding="utf-8")
    (dts_dir / "an7581-custom.dts").write_text(
        '/ { model = "internalized"; };\n', encoding="utf-8"
    )

    q_dir = repo / "targets/airoha/an7581/patches/6.18"
    (q_dir / "00-mainline-backports").mkdir(parents=True)
    (q_dir / "10-openwrt-bsp").mkdir(parents=True)
    (q_dir / "20-custom").mkdir(parents=True)

    # Interleaved internalized patch 608 sits between official 607 and 609.
    internal_608 = (
        "From: Dev <dev@example.com>\n"
        "Subject: [PATCH] step 2 internalized\n"
        "X-Upstream-Source: dros/airoha-pon\n\n"
        "---\n"
        "diff --git a/seq.txt b/seq.txt\n"
        "--- a/seq.txt\n"
        "+++ b/seq.txt\n"
        "@@ -1 +1 @@\n"
        "-step1\n"
        "+step2\n"
    )
    (q_dir / "10-openwrt-bsp/608-internalized.patch").write_text(internal_608, encoding="utf-8")
    (q_dir / "20-custom/999-local.patch").write_text(
        "From: Dev <dev@example.com>\n"
        "Subject: [PATCH] step 4 local\n\n"
        "---\n"
        "diff --git a/seq.txt b/seq.txt\n"
        "--- a/seq.txt\n"
        "+++ b/seq.txt\n"
        "@@ -1 +1 @@\n"
        "-step3\n"
        "+step4\n",
        encoding="utf-8",
    )

    kernel_tree = tmp_path / "kernel"
    _make_git_repo_with_file(kernel_tree, "seq.txt", "step0\n")

    owrt = tmp_path / "openwrt"
    owrt_dts = owrt / "target/linux/airoha/dts"
    owrt_dts.mkdir(parents=True)
    (owrt_dts / "an7581-shared.dts").write_text('/ { model = "shared"; };\n', encoding="utf-8")
    (owrt_dts / "an7581-custom.dts").write_text(
        '/ { model = "overwrite-attempt"; };\n', encoding="utf-8"
    )
    owrt_p = owrt / "target/linux/airoha/patches-6.18"
    owrt_p.mkdir(parents=True)
    (owrt_p / "607-openwrt.patch").write_text(
        "From: Upstream <up@example.com>\nSubject: [PATCH] step 1\n\n---\n"
        "diff --git a/seq.txt b/seq.txt\n--- a/seq.txt\n+++ b/seq.txt\n"
        "@@ -1 +1 @@\n-step0\n+step1\n",
        encoding="utf-8",
    )
    (owrt_p / "609-openwrt.patch").write_text(
        "From: Upstream <up@example.com>\nSubject: [PATCH] step 3\n\n---\n"
        "diff --git a/seq.txt b/seq.txt\n--- a/seq.txt\n+++ b/seq.txt\n"
        "@@ -1 +1 @@\n-step2\n+step3\n",
        encoding="utf-8",
    )

    with patch("dros_build.sync.LAYER_00_GENERIC_PATCHES", ()):
        res = sync_openwrt_patches_and_dts(
            repo,
            openwrt_dir=owrt,
            kernel_stream="6.18",
            verify_tree=kernel_tree,
        )

    assert res["patches_synced"] is True
    assert "an7581-shared.dts" in res["dts_files"]
    assert "an7581-custom.dts" in res["preserved_dts_files"]
    assert (dts_dir / "an7581-custom.dts").read_text(encoding="utf-8") == (
        '/ { model = "internalized"; };\n'
    )
    assert (dts_dir / "an7581-shared.dts").read_text(encoding="utf-8") == (
        '/ { model = "shared"; };\n'
    )

    p607 = q_dir / "10-openwrt-bsp/607-openwrt.patch"
    p608 = q_dir / "10-openwrt-bsp/608-internalized.patch"
    p609 = q_dir / "10-openwrt-bsp/609-openwrt.patch"
    assert parse_upstream_source(p607) == "openwrt/openwrt"
    assert parse_upstream_commit(p607) == res["openwrt_commit"]
    assert p608.read_text(encoding="utf-8") == internal_608
    assert parse_upstream_source(p609) == "openwrt/openwrt"
    assert (q_dir / "20-custom/999-local.patch").is_file()

    layers = {s.layer: s for s in scan_patch_queue(q_dir)}
    assert layers["10-openwrt-bsp"].patch_count == 3
    assert layers["10-openwrt-bsp"].provenance_count == 3


def test_overlay_ubi_preserve_directories_and_uboot_apt_synthesis(tmp_path: Path) -> None:
    rom = tmp_path / "rom"
    overlay = tmp_path / "overlay"
    upper = overlay / "upper"
    (rom / "etc").mkdir(parents=True)
    (rom / "var/lib/dpkg").mkdir(parents=True)
    (rom / "etc/image-id").write_text("v2-image\n", encoding="utf-8")
    (rom / "etc/sysupgrade.conf").write_text(
        "/etc/ssh/\n/var/lib/custom-dir/\n/var/backups/apt-manual.list\n",
        encoding="utf-8",
    )
    (rom / "var/lib/dpkg/status").write_text(
        "Package: systemd\nStatus: install ok installed\n\n",
        encoding="utf-8",
    )

    (upper / "etc/ssh").mkdir(parents=True)
    (upper / "etc/ssh/ssh_host_ed25519_key").write_text("secret-key\n", encoding="utf-8")
    (upper / "var/lib/custom-dir").mkdir(parents=True)
    (upper / "var/lib/custom-dir/state.txt").write_text("keep-me\n", encoding="utf-8")
    (upper / "usr/bin").mkdir(parents=True)
    (upper / "usr/bin/stale").write_text("purge-me\n", encoding="utf-8")
    (upper / ".base-image-id").write_text("v1-image\n", encoding="utf-8")

    # Simulate direct U-Boot Web Recovery upgrade where fit-sysupgrade did not run beforehand.
    (upper / "var/lib/dpkg").mkdir(parents=True)
    (upper / "var/lib/apt").mkdir(parents=True)
    (upper / "var/lib/dpkg/status").write_text(
        "Package: systemd\nStatus: install ok installed\n\n"
        "Package: tcpdump\nStatus: install ok installed\n\n"
        "Package: libpcap0.8\nStatus: install ok installed\n\n",
        encoding="utf-8",
    )
    (upper / "var/lib/apt/extended_states").write_text(
        "Package: libpcap0.8\nArchitecture: arm64\nAuto-Installed: 1\n\n",
        encoding="utf-8",
    )

    overlay_script = (
        REPO_ROOT / "packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi"
    ).read_text(encoding="utf-8")
    fn_body = overlay_script.split("preserve_sysupgrade_paths()", 1)[1].split("\nmain()", 1)[0]
    helper = tmp_path / "reconcile.sh"
    helper.write_text("preserve_sysupgrade_paths()" + fn_body + "\n", encoding="utf-8")

    subprocess.run(
        [
            "sh",
            "-eu",
            "-c",
            f'. "{helper}"; reconcile_upper_version "{rom}" "{overlay}"',
        ],
        check=True,
    )

    assert (upper / ".base-image-id").read_text(encoding="utf-8").strip() == "v2-image"
    assert (upper / "etc/ssh/ssh_host_ed25519_key").read_text(encoding="utf-8") == "secret-key\n"
    assert not (upper / "etc/ssh/ssh").exists(), "Overlapping /etc/ssh/ must not nest ssh/ssh"
    assert (upper / "var/lib/custom-dir/state.txt").read_text(encoding="utf-8") == "keep-me\n"
    assert not (upper / "usr/bin/stale").exists()
    apt_backup = (upper / "var/backups/apt-manual.list").read_text(encoding="utf-8").splitlines()
    assert apt_backup == ["tcpdump"]


def test_sync_detects_already_applied_patch_and_kmod_manifest_sync(tmp_path: Path) -> None:
    import shutil

    import yaml

    from dros_build.sync import _apply_and_refresh

    tree = tmp_path / "kernel"
    _make_git_repo_with_file(tree, "hello.txt", "line1\nline2-patched\nline3\n")
    src_patch = tmp_path / "001-upstreamed.patch"
    src_patch.write_text(
        "From: Dev <dev@example.com>\nSubject: [PATCH] demo\n\n---\n"
        "diff --git a/hello.txt b/hello.txt\n"
        "--- a/hello.txt\n+++ b/hello.txt\n"
        "@@ -1,3 +1,3 @@\n line1\n-line2\n+line2-patched\n line3\n",
        encoding="utf-8",
    )
    dst_patch = tmp_path / "out.patch"
    mode = _apply_and_refresh(tree, src_patch, dst_patch, "deadbeef", "backport/001.patch")
    assert mode == "already_applied"
    assert not dst_patch.exists()

    repo_copy = tmp_path / "dros"
    shutil.copytree(
        REPO_ROOT,
        repo_copy,
        ignore=shutil.ignore_patterns(
            ".git", "__pycache__", "build", "out", ".pytest_cache", ".ruff_cache"
        ),
    )
    configure_kernel_tracking(
        repo_copy,
        channel="pinned",
        target_version="6.18.99",
        sync_lock=True,
        releases_payload=_SAMPLE_RELEASES,
        sha256_override="b" * 64,
    )
    assert validate_repo(repo_copy) == []
    for kmod_pkg in ("airoha-pon-modules", "airoha-mt76-modules"):
        data = yaml.safe_load(
            (repo_copy / "packages" / kmod_pkg / "package.yaml").read_text(encoding="utf-8")
        )
        assert data["version"] == "6.18.99-1"
        assert "linux-image-6.18.99-dros-an7581" in data["depends"]

    # Mutate board DTB to a non-existent DTS and verify validate_repo catches it.
    hg_yaml = repo_copy / "boards/fiberhome/hg5382a/board.yaml"
    hg_data = yaml.safe_load(hg_yaml.read_text(encoding="utf-8"))
    hg_data["boot"]["dtb"] = "an7581-nonexistent-board.dtb"
    hg_yaml.write_text(yaml.safe_dump(hg_data, sort_keys=False), encoding="utf-8")
    errs = validate_repo(repo_copy)
    assert any("no matching DTS" in e for e in errs)


def test_select_board_packages_fails_fast_on_missing_local_deb(tmp_path: Path) -> None:
    boards = load_all_boards(REPO_ROOT)
    suite_cfg = _load_suite_yaml(REPO_ROOT, "bookworm")
    k_debs = tmp_path / "k"
    u_debs = tmp_path / "u"
    k_debs.mkdir()
    u_debs.mkdir()
    _make_fake_deb(
        k_debs / "linux-image-6.18.71-dros-an7581.deb",
        "linux-image-6.18.71-dros-an7581",
    )
    with pytest.raises(FileNotFoundError, match="Required local DROS .deb package"):
        select_board_packages(
            boards["fiberhome_hg5382a"],
            suite_cfg,
            kernel_deb_dir=k_debs,
            userspace_deb_dir=u_debs,
            kernel_stream="6.18",
            include_sudo=True,
        )


def test_network_of_fullname_links_forwarding_sysctl_and_hostapd_hook() -> None:
    gdm1_link = (
        REPO_ROOT / "features/offload-airoha-ppe/rootfs/etc/systemd/network/10-gdm1-conduit.link"
    ).read_text(encoding="utf-8")
    gdm2_link = (
        REPO_ROOT / "features/pon-airoha-xpon/rootfs/etc/systemd/network/10-pon0-gdm2.link"
    ).read_text(encoding="utf-8")
    gdm4_link = (
        REPO_ROOT / "features/phy-maxlinear-gpy211/rootfs/etc/systemd/network/10-lan1-gdm4.link"
    ).read_text(encoding="utf-8")
    wlan_link = (
        REPO_ROOT / "features/wifi-mt7916-wed/rootfs/etc/systemd/network/12-wlan-mt7916.link"
    ).read_text(encoding="utf-8")
    assert not (
        REPO_ROOT / "features/router-core/rootfs/etc/systemd/network/10-pon0-gdm2.link"
    ).exists()
    assert not (
        REPO_ROOT / "features/router-core/rootfs/etc/systemd/network/10-gdm1-conduit.link"
    ).exists()
    assert "Property=OF_FULLNAME=*/ethernet@1" in gdm1_link
    assert "Property=OF_FULLNAME=*/ethernet@2" in gdm2_link
    assert "Property=OF_FULLNAME=*/ethernet@4" in gdm4_link
    assert "Type=wlan" in wlan_link
    assert "NamePolicy=keep kernel" in wlan_link
    for link_txt in (gdm1_link, gdm2_link, gdm4_link, wlan_link):
        assert "MACAddressPolicy=none" in link_txt
        assert "Property=ID_NET_NAME_PATH" not in link_txt

    sysctl_txt = (
        REPO_ROOT / "features/router-core/rootfs/etc/sysctl.d/20-router-forwarding.conf"
    ).read_text(encoding="utf-8")
    assert "net.ipv4.ip_forward = 1" in sysctl_txt
    assert "net.ipv6.conf.all.forwarding = 1" in sysctl_txt

    nft_txt = (REPO_ROOT / "features/router-core/rootfs/etc/nftables.conf").read_text(
        encoding="utf-8"
    )
    nft_rules = "\n".join(
        line for line in nft_txt.splitlines() if not line.lstrip().startswith("#")
    )
    assert 'include "/etc/nftables.d/*.nft"' in nft_rules
    assert "pon0" not in nft_rules
    assert "udp sport 547 udp dport 546 accept" in nft_rules
    assert "tcp flags syn tcp option maxseg size set rt mtu" in nft_txt
    assert "meta l4proto { tcp, udp } ct state established flow add @f" in nft_txt

    pon_nft = (REPO_ROOT / "features/pon-core/rootfs/etc/nftables.d/10-pon0.nft").read_text(
        encoding="utf-8"
    )
    assert "redefine FLOWTABLE_DEVS = { pon0, lan1, lan2, lan3, lan4 }" in pon_nft
    assert (REPO_ROOT / "features/pon-core/rootfs/etc/systemd/network/20-pon0.network").is_file()
    assert not (
        REPO_ROOT / "features/pon-airoha-xpon/rootfs/etc/nftables.d/10-pon0.nft"
    ).exists()
    assert not (
        REPO_ROOT / "features/pon-airoha-xpon/rootfs/etc/systemd/network/20-pon0.network"
    ).exists()

    dropin = (
        REPO_ROOT
        / "features/wifi-mt7916-wed/rootfs/etc/systemd/system"
        / "hostapd.service.d/10-nft-flowtable-offload.conf"
    )
    assert dropin.is_file()
    assert "/usr/libexec/nft-flowtable-wlan-hook" in dropin.read_text(encoding="utf-8")

    hostapd_dir = REPO_ROOT / "features/wifi-mt7916-wed/rootfs/etc/hostapd"
    assert (hostapd_dir / "wlan0.conf.example").is_file()
    assert (hostapd_dir / "wlan1.conf.example").is_file()
    assert not (hostapd_dir / "wlan0.conf").exists()
    assert not (hostapd_dir / "wlan1.conf").exists()
    assert not (hostapd_dir / "hostapd.conf").exists()


def test_pon_feature_decoupling_and_pon_conf_path(tmp_path: Path) -> None:
    from dros_build.loader import resolve_board

    pon_boards = load_all_boards(REPO_ROOT)
    hg5382a = pon_boards["fiberhome_hg5382a"]
    assert "pon-core" in hg5382a.capabilities
    assert "pon-airoha-xpon" in hg5382a.capabilities
    assert "pon-userspace" in hg5382a.packages
    assert "airoha-pon-modules" in hg5382a.packages
    assert "pond@line0.service" in hg5382a.enable_services
    assert "dnsmasq.service" in hg5382a.enable_services
    assert "networkd-resolvconf.path" in hg5382a.enable_services

    eth_board_yaml = tmp_path / "eth-router.yaml"
    eth_board_yaml.write_text(
        """
apiVersion: dros.io/v1alpha1
kind: Board
id: generic_eth_router
vendor: Generic
model: EthRouter
target:
  family: airoha
  subtarget: an7581
  arch: arm64
boot:
  format: fit-ubi-external-rootfs
  kernel_loadaddr: "0x8c000000"
  dtb: an7581-evb-multievb.dtb
  max_fit_size_mib: 58
  max_uncompressed_kernel_mib: 36
capabilities:
  - router-core
""",
        encoding="utf-8",
    )
    eth_board = resolve_board(REPO_ROOT, eth_board_yaml)
    assert "pon-core" not in eth_board.capabilities
    assert "pon-airoha-xpon" not in eth_board.capabilities
    assert "airoha-pon-modules" not in eth_board.packages
    assert "pon-userspace" not in eth_board.packages
    assert "pond@line0.service" not in eth_board.enable_services
    assert "dnsmasq.service" in eth_board.enable_services
    assert all("pon-core" not in p.as_posix() for p in eth_board.rootfs_dirs)
    assert all("pon-airoha-xpon" not in p.as_posix() for p in eth_board.rootfs_dirs)

    for rel in (
        "packages/pon-userspace/package.yaml",
        "packages/pon-userspace/systemd/pond@.service",
    ):
        txt = (REPO_ROOT / rel).read_text(encoding="utf-8")
        assert "/etc/pon/pon.conf" in txt
        assert "/etc/airoha-pon/pon.conf" not in txt
    assert not (REPO_ROOT / "packages/airoha-pon-userspace").exists()


def test_networkd_resolvconf_syncs_dns_and_respects_ppp_or_manual(tmp_path: Path) -> None:
    import os

    script = REPO_ROOT / "features/router-core/rootfs/usr/libexec/networkd-resolvconf"
    state_file = tmp_path / "state"
    resolv_file = tmp_path / "resolv.conf"

    state_file.write_text(
        "OPER_STATE=routable\nDNS=223.5.5.5 127.0.0.1 192.168.1.1 2400:3200::1\n",
        encoding="utf-8",
    )
    resolv_file.write_text(
        "# Populated dynamically by pppd (usepeerdns) or "
        "systemd-networkd (networkd-resolvconf).\n",
        encoding="utf-8",
    )
    env = {
        **os.environ,
        "NETWORKD_STATE_FILE": str(state_file),
        "RESOLV_CONF_FILE": str(resolv_file),
    }
    subprocess.run(["/bin/sh", str(script)], env=env, check=True)
    rendered = resolv_file.read_text(encoding="utf-8")
    assert "nameserver 223.5.5.5\n" in rendered
    assert "nameserver 2400:3200::1\n" in rendered
    assert "127.0.0.1" not in rendered
    assert "192.168.1.1" not in rendered

    # Active PPPoE resolv.conf must not be clobbered.
    ppp_txt = (
        "# PPP: This file was written by /etc/ppp/ip-up.d/0000usepeerdns.\n"
        "nameserver 9.9.9.9\n"
    )
    resolv_file.write_text(ppp_txt, encoding="utf-8")
    subprocess.run(["/bin/sh", str(script)], env=env, check=True)
    assert resolv_file.read_text(encoding="utf-8") == ppp_txt

    # Realistic Debian 0000usepeerdns state: no "# PPP:" header, active ppp0 + backup file.
    usepeerdns_txt = (
        "nameserver 202.96.128.86\n"
        "# Managed by networkd-resolvconf from /run/systemd/netif/state.\n"
    )
    backup_file = tmp_path / "resolv.conf.pppd-backup.ppp0"
    sys_net = tmp_path / "sys-net"
    (sys_net / "ppp0").mkdir(parents=True)
    backup_file.write_text("# Managed by networkd-resolvconf from /run/systemd/netif/state.\n")
    resolv_file.write_text(usepeerdns_txt, encoding="utf-8")
    empty_state = tmp_path / "state-empty"
    empty_state.write_text("OPER_STATE=degraded\nDNS=\n", encoding="utf-8")
    env_active_ppp = {
        **os.environ,
        "NETWORKD_STATE_FILE": str(empty_state),
        "RESOLV_CONF_FILE": str(resolv_file),
        "SYS_CLASS_NET_DIR": str(sys_net),
    }
    subprocess.run(["/bin/sh", str(script)], env=env_active_ppp, check=True)
    assert resolv_file.read_text(encoding="utf-8") == usepeerdns_txt
    assert backup_file.is_file()

    # Stale backup left after hard power loss (ppp0 absent) must be cleaned up and resynced.
    (sys_net / "ppp0").rmdir()
    env_stale_ppp = {
        **os.environ,
        "NETWORKD_STATE_FILE": str(state_file),
        "RESOLV_CONF_FILE": str(resolv_file),
        "SYS_CLASS_NET_DIR": str(sys_net),
    }
    subprocess.run(["/bin/sh", str(script)], env=env_stale_ppp, check=True)
    assert not backup_file.exists()
    recovered = resolv_file.read_text(encoding="utf-8")
    assert "nameserver 223.5.5.5\n" in recovered
    assert "nameserver 2400:3200::1\n" in recovered

    # Manual user resolv.conf without managed marker must not be clobbered.
    manual_txt = "nameserver 1.1.1.1\n"
    resolv_file.write_text(manual_txt, encoding="utf-8")
    subprocess.run(["/bin/sh", str(script)], env=env_stale_ppp, check=True)
    assert resolv_file.read_text(encoding="utf-8") == manual_txt


def test_wan_pppoe_templates_and_ipv6_pd_config() -> None:
    rc_root = REPO_ROOT / "features/router-core/rootfs"
    pc_root = REPO_ROOT / "features/pon-core/rootfs"

    # Keep router-core active config strictly free of PON-specific device/service names.
    for path in rc_root.rglob("*"):
        if path.is_file():
            non_comments = "\n".join(
                line
                for line in path.read_text(encoding="utf-8").splitlines()
                if not line.lstrip().startswith("#")
            )
            assert "pon0" not in non_comments, f"unexpected pon0 reference in {path}"
            assert "pond" not in non_comments, f"unexpected pond reference in {path}"

    ppp_unit = (rc_root / "usr/lib/systemd/system/ppp@.service").read_text(encoding="utf-8")
    assert "ExecStart=/usr/sbin/pppd call %I nodetach" in ppp_unit
    assert "Restart=always" in ppp_unit
    assert "ConditionFileNotEmpty=/etc/ppp/peers/%I" in ppp_unit

    pon_dropin = (pc_root / "usr/lib/systemd/system/ppp@.service.d/10-pon.conf").read_text(
        encoding="utf-8"
    )
    assert "After=pond@line0.service" in pon_dropin

    provider_ex = (rc_root / "etc/ppp/peers/provider.example").read_text(encoding="utf-8")
    for token in ("noauth", "plugin pppoe.so", "nic-wan", "usepeerdns", "+ipv6"):
        assert token in provider_ex

    ip_down_hook = rc_root / "etc/ppp/ip-down.d/99-networkd-resolvconf"
    assert ip_down_hook.is_file()
    assert ip_down_hook.stat().st_mode & 0o111

    for rel in (
        "etc/systemd/network/20-pon0-vlan.conf.example",
        "etc/systemd/network/30-pon0.41.netdev.example",
        "etc/systemd/network/31-pon0.41.network.example",
    ):
        assert (pc_root / rel).is_file()
    assert not (pc_root / "etc/systemd/network/20-pon0.network.d").exists()

    br_lan = (rc_root / "etc/systemd/network/25-br-lan.network").read_text(encoding="utf-8")
    assert "DHCPPrefixDelegation=yes" in br_lan

    ppp_v6 = (rc_root / "etc/systemd/network/30-ppp-ipv6.network").read_text(encoding="utf-8")
    for token in (
        "Name=ppp*",
        "RequiredForOnline=no",
        "KeepConfiguration=yes",
        "DHCP=ipv6",
        "IPv6AcceptRA=yes",
        "WithoutRA=solicit",
        "DHCPv6Client=always",
    ):
        assert token in ppp_v6

    nft_txt = (rc_root / "etc/nftables.conf").read_text(encoding="utf-8")
    assert "ip6 daddr fe80::/10 udp sport 547 udp dport 546 accept" in nft_txt


def test_optional_router_kconfig_symbols_preserved_against_defconfig_trim(
    tmp_path: Path,
) -> None:
    from dros_build.kernel import (
        _collect_feature_kconfig_fragments,
        _parse_kconfig,
        _unused_defconfig_disables,
    )

    base_cfg = _parse_kconfig(REPO_ROOT / "targets/airoha/an7581/kconfig/base.config")
    assert base_cfg.get("CONFIG_WIREGUARD") == "m"

    feat_frag = tmp_path / "features.config"
    feat_frag.write_text(_collect_feature_kconfig_fragments(REPO_ROOT), encoding="utf-8")
    feat_cfg = _parse_kconfig(feat_frag)
    for sym in (
        "CONFIG_NTFS3_FS",
        "CONFIG_USB_NET_DRIVERS",
        "CONFIG_USB_RTL8152",
        "CONFIG_USB_NET_CDCETHER",
        "CONFIG_USB_NET_CDC_NCM",
        "CONFIG_USB_NET_RNDIS_HOST",
    ):
        assert feat_cfg.get(sym) == "m"

    fake_defconfig = tmp_path / "defconfig"
    fake_defconfig.write_text(
        "CONFIG_WIREGUARD=m\nCONFIG_USB_NET_DRIVERS=m\nCONFIG_L2TP=m\nCONFIG_DRM=m\n",
        encoding="utf-8",
    )
    keep = {
        sym
        for cfg in (base_cfg, feat_cfg)
        for sym, val in cfg.items()
        if val in ("y", "m")
    }
    disables = _unused_defconfig_disables(fake_defconfig, keep_symbols=keep)
    assert "# CONFIG_WIREGUARD is not set" not in disables
    assert "# CONFIG_USB_NET_DRIVERS is not set" not in disables
    assert "# CONFIG_L2TP is not set" in disables
    assert "# CONFIG_DRM is not set" in disables




