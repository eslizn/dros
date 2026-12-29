"""Exercise runtime scripts against temporary files, never a live UBI volume."""

import os
import shutil
import subprocess
from pathlib import Path

import pytest

from dros_build.fit_image import render_its
from dros_build.kernel import _source_stamp
from dros_build.loader import load_all_boards
from dros_build.qemu_verify import _assert_marker_contains
from dros_build.rootfs import _render_customize_script
from dros_build.sync import sync_ponwrt_patches_and_dts

ROOT = Path(__file__).resolve().parents[2]
OVERLAY = ROOT / "packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi"
UPGRADE = ROOT / "packages/fit-ubi-upgrade/sbin/fit-sysupgrade"


@pytest.mark.parametrize("mode,device", [("xgspon", "omci0"), ("epon-10g-1g", "oam0")])
def test_pon_init(tmp_path, mode, device):
    src = ROOT / "packages/airoha-pon-userspace"
    conf = tmp_path / "pon.conf"
    conf.write_text(
        (src / "etc/airoha-pon/pon.conf").read_text().replace("mode ''", f"mode '{mode}'")
    )
    result = subprocess.check_output(
        ["sh", "-ec", 'ponctl(){ :; }; ip(){ printf "%s" "$3"; }; . "$0"',
         src / "libexec/pon-line-init", "line0"],
        env=dict(os.environ, PON_CONF_FILE=str(conf), PON_SKIP_NETDEV_WAIT="1"), text=True,
    )
    assert result == device


def test_migration_restarts(tmp_path):
    script = OVERLAY.read_text().split("preserve_sysupgrade_paths()", 1)[1]
    functions = "preserve_sysupgrade_paths()" + script.split("main() {")[0]
    command = functions + "\nreconcile_upper_version rom ov"
    rom = tmp_path / "rom/etc"
    etc = tmp_path / "ov/upper/etc"
    for path in (rom, etc):
        path.mkdir(parents=True)
    (rom / "image-id").write_text("v2\n")
    (rom / "dros-root-only").touch()
    (rom / "shadow").write_text("root::0:0:99999:7:::\n")
    (etc / "shadow").write_text("root:!:0::::::\nadmin:!:0::::::\n")
    (etc / "keep").write_text("test")
    (etc.parent / ".base-image-id").write_text("v1\n")
    stop = 'mv "$ruv_upper" "$ruv_prev"'
    interrupted = command.replace(stop, stop + "; exit 42")
    assert subprocess.run(["sh", "-eu", "-c", interrupted], cwd=tmp_path).returncode == 42
    subprocess.run(["sh", "-eu", "-c", command], cwd=tmp_path, check=True)
    assert (etc / "keep").read_text() == "test"
    assert (etc / "shadow").read_text() == (rom / "shadow").read_text()
    assert (etc.parent / ".base-image-id").read_text().strip() == "v2"


def test_mount_error_is_not_reset():
    body = OVERLAY.read_text().split('if ! mount -t ubifs', 1)[1].split("# Mainline")[0]
    assert "exit 1" in body and "ubirmvol" not in body and "mkfs" not in body


@pytest.mark.skipif(not shutil.which("mkimage"), reason="requires u-boot-tools")
def test_fit_corruption(tmp_path):
    board = load_all_boards(ROOT)["fiberhome_hg5382a"]
    for name in ("Image.gz", board.dtb, "initramfs.cpio.xz", "rootfs.squashfs"):
        (tmp_path / name).write_bytes(bytes(4096))
    (tmp_path / "test.its").write_text(render_its(board))
    subprocess.run(["mkimage", "-E", "-p", "0x1000", "-B", "0x1000",
                    "-f", "test.its", "image"], check=True, cwd=tmp_path)
    script = UPGRADE.read_text().split("# Locate UBI")[0]
    image = tmp_path / "image"
    valid = image.read_bytes()
    for payload, expected in [(valid, 0), (valid[:-4096], 1), (valid[:-1] + b"x", 1)]:
        image.write_bytes(payload)
        run = subprocess.run(["sh", "-c", script, "test", "--force", image])
        assert run.returncode == expected


def test_sync_failure_preserves_custom(tmp_path):
    for name in ("upstreams.lock.yaml", "matrix.yaml"):
        shutil.copy(ROOT / name, tmp_path)
    custom = tmp_path / "targets/airoha/an7581/patches/6.18/20-custom"
    custom.mkdir(parents=True)
    (custom / "local.patch").write_text("keep")
    (tmp_path / "targets/airoha/an7581/dts").mkdir()
    src = tmp_path / "target/linux/airoha"
    (src / "dts").mkdir(parents=True)
    (src / "dts/an7581-test.dts").touch()
    (src / "patches-6.18").mkdir()
    (src / "patches-6.18/test.patch").touch()
    with pytest.raises(subprocess.CalledProcessError):
        sync_ponwrt_patches_and_dts(tmp_path, ponwrt_dir=tmp_path, verify_tree=tmp_path/"missing")
    assert (custom / "local.patch").read_text() == "keep"
    assert not (tmp_path / "targets/airoha/an7581/dts/an7581-test.dts").exists()


def test_cache_changes_with_inputs(tmp_path):
    tar = tmp_path / "linux.tar"
    tar.touch()
    src = tmp_path / "dts"
    src.mkdir()
    stamps = set()
    for content in ("first", "second"):
        (src / "board.dts").write_text(content)
        stamps.add(_source_stamp(tar, tmp_path / "patches", src, ("board.dtb",)))
    assert len(stamps) == 2


def test_echo_not_success():
    with pytest.raises(RuntimeError):
        _assert_marker_contains("false && echo POND_OK\n", "PON", "POND_OK")


def test_key_only_and_missing_wifi(tmp_path):
    board = load_all_boards(ROOT)["fiberhome_hg5585f-ct"]
    hook = _render_customize_script(
        tmp_path, board, kernel_release="6", image_id="v2", hostname="test", local_debs=[],
        extracted_initramfs=tmp_path / "initrd", ssh_authorized_keys="test",
    )
    assert "root/.ssh/authorized_keys" in hook
    assert "PermitRootLogin prohibit-password" in hook
    assert "useradd" not in hook and "ssh_host_*" in hook
    firmware = hook[hook.index("# 5."):hook.index("# 6.")]
    result = subprocess.run(["sh", "-ec", firmware], env=dict(os.environ, ROOT=str(tmp_path)))
    assert result.returncode != 0


def test_restore_skips_unavailable(tmp_path):
    script = ROOT / "packages/initramfs-overlay-ubi/sbin/apt-restore-packages"
    listing = tmp_path / "manual"
    listing.write_text("linux-image-old\nnot-found\ncurl\n")
    result = subprocess.check_output(
        ["bash", "-ec", """apt-cache(){ [ "$2" = curl ] && echo 'Candidate: 1'; }
        apt-get(){ echo "$*"; }; . "$0" """, script, listing], text=True,
    )
    assert result.splitlines() == ["update", "install -y -- curl"]


def test_root_first_login_policy(tmp_path):
    hook = _render_customize_script(
        ROOT, load_all_boards(ROOT)["fiberhome_hg5382a"], kernel_release="6", image_id="v1",
        hostname="test", local_debs=[], extracted_initramfs=tmp_path / "initrd",
        ssh_authorized_keys="",
    )
    assert "useradd" not in hook
    assert "passwd -d root" in hook and "chage -d 0 root" in hook
    assert "PermitEmptyPasswords no" in hook
    assert "Match User root LocalAddress 192.168.1.1 Address 192.168.1.0/24" in hook
    assert "PermitEmptyPasswords yes" in hook
    subprocess.run(["sh", "-n"], input=hook, check=True, text=True)


def test_console_rejects_failed_command(tmp_path):
    from dros_build.qemu_verify import _SerialConsole

    with (
        (tmp_path / "console.log").open("w") as log,
        subprocess.Popen(
            ["sh"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
        ) as process,
    ):
        con = _SerialConsole(process, log)
        try:
            assert con.run_cmd("printf 'ok'", "SUCCESS", 2).strip() == "ok"
            with pytest.raises(RuntimeError, match="rc=1"):
                con.run_cmd("false; echo POND_OK", "FAIL", 2)
        finally:
            process.terminate()
