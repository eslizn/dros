"""Automated QEMU aarch64 + nandsim end-to-end acceptance verifier for DROS FIT images."""

from __future__ import annotations

import os
import re
import select
import shutil
import subprocess
import tempfile
import time
from pathlib import Path
from typing import Any

from dros_build.fit_image import FIT_ALIGN_BYTES, MIB

DEFAULT_MIN_RESERVE_LEBS = 500
LOGIN_PROMPT_RE = re.compile(r"([a-zA-Z0-9._-]+) login:")


class _SerialConsole:
    def __init__(self, proc: subprocess.Popen[bytes], log_fh: Any) -> None:
        self.proc = proc
        self.log_fh = log_fh
        self.buf = ""

    def _read_some(self, timeout: float = 0.25) -> bool:
        assert self.proc.stdout is not None
        rlist, _, _ = select.select([self.proc.stdout], [], [], timeout)
        if not rlist:
            return False
        chunk = os.read(self.proc.stdout.fileno(), 4096)
        if not chunk:
            return False
        text = chunk.decode("utf-8", errors="replace")
        self.buf += text
        self.log_fh.write(text)
        self.log_fh.flush()
        return True

    def wait_for(self, needles: tuple[str, ...], timeout: float = 120.0) -> str:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for needle in needles:
                if needle in self.buf:
                    return needle
            if self.proc.poll() is not None:
                raise RuntimeError(
                    f"QEMU exited early (rc={self.proc.returncode}) waiting for {needles}"
                )
            self._read_some(0.25)
        raise TimeoutError(f"Timed out waiting for {needles}. Tail:\n{self.buf[-1200:]}")

    def wait_for_regex(self, pattern: re.Pattern[str], timeout: float = 180.0) -> re.Match[str]:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            match = pattern.search(self.buf)
            if match is not None:
                return match
            if "(initramfs)" in self.buf:
                raise RuntimeError(f"Dropped to initramfs shell:\n{self.buf[-1200:]}")
            if self.proc.poll() is not None:
                raise RuntimeError(
                    f"QEMU exited early (rc={self.proc.returncode}) waiting for {pattern.pattern}"
                )
            self._read_some(0.25)
        raise TimeoutError(f"Timed out waiting for {pattern.pattern}. Tail:\n{self.buf[-1200:]}")

    def send(self, text: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(text.encode("utf-8"))
        self.proc.stdin.flush()

    def drain(self, duration: float = 0.3) -> None:
        end = time.monotonic() + duration
        while time.monotonic() < end:
            self._read_some(0.1)

    def clear_buf(self) -> None:
        self.buf = ""

    def run_cmd(self, cmd: str, marker: str, timeout: float = 90.0) -> str:
        self.clear_buf()
        self.send(
            f"printf '\\n__BEGIN_%s__\\n' {marker}; "
            f"(set -e; {cmd}); printf '\\n__RC_%s=%s__\\n' {marker} $?\n"
        )
        match = self.wait_for_regex(
            re.compile(rf"(?m)^__RC_{marker}=(\d+)__\r?$"), timeout=timeout
        )
        begin = f"__BEGIN_{marker}__"
        if begin not in self.buf[:match.start()]:
            raise RuntimeError(f"Missing command boundary for {marker}")
        output = self.buf[:match.start()].split(begin)[-1]
        if match.group(1) != "0":
            raise RuntimeError(f"{marker} failed (rc={match.group(1)}): {output}")
        return output


def _fdtget_str(itb: Path, node: str, prop: str, fmt: str | None = None) -> str:
    cmd = ["fdtget"]
    if fmt:
        cmd.extend(["-t", fmt])
    cmd.extend([str(itb), node, prop])
    res = subprocess.run(cmd, check=True, capture_output=True, text=True)
    return res.stdout.strip()


def _extract_fit_subimage(itb: Path, node_name: str, out_path: Path) -> None:
    listing = subprocess.run(
        ["dumpimage", "-l", str(itb)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    idx: int | None = None
    pat = re.compile(rf"^\s*Image\s+(\d+)\s+\({re.escape(node_name)}\)")
    for line in listing.splitlines():
        match = pat.match(line)
        if match:
            idx = int(match.group(1))
            break
    if idx is None:
        raise ValueError(f"FIT subimage '{node_name}' not found in {itb}")
    subprocess.run(
        ["dumpimage", "-T", "flat_dt", "-p", str(idx), "-o", str(out_path), str(itb)],
        check=True,
        capture_output=True,
    )


def _extract_boot_artifacts(image_itb: Path, stage_dir: Path) -> tuple[Path, Path]:
    stage_dir.mkdir(parents=True, exist_ok=True)
    kernel_gz = stage_dir / "Image.gz"
    raw_kernel = stage_dir / "Image"
    initramfs = stage_dir / "initramfs.cpio.xz"

    _extract_fit_subimage(image_itb, "kernel-1", kernel_gz)
    with raw_kernel.open("wb") as out_fh:
        subprocess.run(["gzip", "-dc", str(kernel_gz)], stdout=out_fh, check=True)
    _extract_fit_subimage(image_itb, "ramdisk-1", initramfs)
    return raw_kernel, initramfs


def _build_v2_itb(source_itb: Path, stage_dir: Path, v2_image_id: str) -> Path:
    """Create a sibling v2 FIT .itb with an updated /etc/image-id for live upgrade testing."""
    stage_dir.mkdir(parents=True, exist_ok=True)
    kernel_gz = stage_dir / "Image.gz"
    dtb = stage_dir / "board.dtb"
    initramfs = stage_dir / "initramfs.cpio.xz"
    v1_squashfs = stage_dir / "v1.squashfs"
    v2_squashfs = stage_dir / "v2.squashfs"
    v2_root = stage_dir / "v2-root"
    v2_its = stage_dir / "v2.its"
    v2_itb = stage_dir / "v2.itb"

    _extract_fit_subimage(source_itb, "kernel-1", kernel_gz)
    _extract_fit_subimage(source_itb, "fdt-1", dtb)
    _extract_fit_subimage(source_itb, "ramdisk-1", initramfs)

    rootfs_pos = int(_fdtget_str(source_itb, "/images/rootfs", "data-position", fmt="u"))
    rootfs_sz = int(_fdtget_str(source_itb, "/images/rootfs", "data-size", fmt="u"))
    loadaddr = int(_fdtget_str(source_itb, "/images/kernel-1", "load", fmt="x"), 16)
    compat = _fdtget_str(source_itb, "/configurations/config-1", "compatible")

    with source_itb.open("rb") as src_fh, v1_squashfs.open("wb") as dst_fh:
        src_fh.seek(rootfs_pos)
        dst_fh.write(src_fh.read(rootfs_sz))

    use_sudo = os.geteuid() != 0 and shutil.which("sudo") is not None
    prefix = ["sudo"] if use_sudo else []
    if v2_root.exists():
        subprocess.run([*prefix, "rm", "-rf", str(v2_root)], check=True)
    subprocess.run([*prefix, "unsquashfs", "-d", str(v2_root), str(v1_squashfs)], check=True)
    subprocess.run(
        [
            *prefix,
            "sh",
            "-c",
            'printf "%s\\n" "$1" >"$2/etc/image-id"',
            "sh",
            v2_image_id,
            str(v2_root),
        ],
        check=True,
    )
    if v2_squashfs.exists():
        subprocess.run([*prefix, "rm", "-f", str(v2_squashfs)], check=True)
    subprocess.run(
        [
            *prefix,
            "mksquashfs",
            str(v2_root),
            str(v2_squashfs),
            "-comp",
            "xz",
            "-b",
            "256K",
            "-Xbcj",
            "arm",
            "-noappend",
        ],
        check=True,
    )
    if use_sudo:
        owner = f"{os.getuid()}:{os.getgid()}"
        subprocess.run(["sudo", "chown", owner, str(v2_squashfs)], check=True)
        subprocess.run(["sudo", "rm", "-rf", str(v2_root)], check=True)
    else:
        shutil.rmtree(v2_root, ignore_errors=True)

    load_hex = f"0x{loadaddr:x}"
    v2_its.write_text(
        f"""/dts-v1/;
/ {{
\tdescription = "DROS synthetic v2 upgrade test FIT";
\t#address-cells = <1>;
\timages {{
\t\tkernel-1 {{
\t\t\tdescription = "Linux Kernel (arm64)";
\t\t\tdata = /incbin/("{kernel_gz.name}");
\t\t\ttype = "kernel";
\t\t\tarch = "arm64";
\t\t\tos = "linux";
\t\t\tcompression = "gzip";
\t\t\tload = <{load_hex}>;
\t\t\tentry = <{load_hex}>;
\t\t\thash-2 {{ algo = "sha256"; }};
\t\t}};
\t\tfdt-1 {{
\t\t\tdescription = "Flattened Device Tree";
\t\t\tdata = /incbin/("{dtb.name}");
\t\t\ttype = "flat_dt";
\t\t\tarch = "arm64";
\t\t\tcompression = "none";
\t\t\thash-2 {{ algo = "sha256"; }};
\t\t}};
\t\tramdisk-1 {{
\t\t\tdescription = "Debian initramfs";
\t\t\tdata = /incbin/("{initramfs.name}");
\t\t\ttype = "ramdisk";
\t\t\tarch = "arm64";
\t\t\tos = "linux";
\t\t\tcompression = "none";
\t\t\thash-2 {{ algo = "sha256"; }};
\t\t}};
\t\trootfs {{
\t\t\tdescription = "Read-only SquashFS v2";
\t\t\tdata = /incbin/("{v2_squashfs.name}");
\t\t\ttype = "filesystem";
\t\t\tarch = "arm64";
\t\t\tcompression = "none";
\t\t\thash-2 {{ algo = "sha256"; }};
\t\t}};
\t}};
\tconfigurations {{
\t\tdefault = "config-1";
\t\tconfig-1 {{
\t\t\tdescription = "DROS v2 test";
\t\t\tcompatible = "{compat}";
\t\t\tkernel = "kernel-1";
\t\t\tfdt = "fdt-1";
\t\t\tramdisk = "ramdisk-1";
\t\t\tloadables = "rootfs";
\t\t}};
\t}};
}};
""",
        encoding="utf-8",
    )
    subprocess.run(
        [
            "mkimage",
            "-E",
            "-B",
            f"0x{FIT_ALIGN_BYTES:x}",
            "-p",
            f"0x{FIT_ALIGN_BYTES:x}",
            "-f",
            str(v2_its),
            str(v2_itb),
        ],
        cwd=stage_dir,
        check=True,
        capture_output=True,
    )
    if v2_itb.stat().st_size > 58 * MIB:
        raise ValueError(f"Synthetic v2 FIT exceeded 58 MiB: {v2_itb.stat().st_size}")
    return v2_itb


def _login_root(con: _SerialConsole) -> None:
    con.wait_for_regex(LOGIN_PROMPT_RE, timeout=200.0)
    con.clear_buf()
    con.send("root\n")
    prompt = con.wait_for(("Password:", "New password:", "# "), timeout=30)
    if prompt == "Password:":
        con.clear_buf()
        con.send("\n")
        prompt = con.wait_for(("New password:", "Login incorrect"), timeout=30)
    if prompt != "New password:":
        raise RuntimeError("Expected first-login password change on a no-key image")
    password = os.urandom(16).hex() + "Aa!"
    for expected in ("Retype new password:", "# "):
        con.clear_buf()
        con.send(password + "\n")
        con.wait_for((expected,), timeout=30)
    con.run_cmd("test \"$(id -u)\" = 0", "ROOT")
    con.send("stty -echo\n")
    con.drain()


def _assert_marker_contains(output: str, marker: str, expected: str) -> None:
    lines = [line.strip() for line in output.splitlines()]
    if expected not in lines and not (
        marker in {"MOUNTS", "PON"} and " " in expected
        and any(expected in line for line in lines)
    ):
        raise RuntimeError(f"QEMU check {marker} missing expected '{expected}'. Output:\n{output}")


def _extract_kv(output: str, key: str) -> str | None:
    prefix = f"{key}="
    for raw in output.splitlines():
        line = raw.strip()
        if line.startswith(prefix):
            return line[len(prefix) :].strip()
    return None


def _evaluate_failed_units(output: str) -> tuple[list[str], str]:
    """Validate systemd failed units, allowing only pond@line0.service EX_CONFIG (78) in QEMU."""
    count_str = _extract_kv(output, "FAILED_UNITS")
    list_str = _extract_kv(output, "FAILED_LIST")
    if count_str is None or not count_str.isdigit() or list_str is None:
        raise RuntimeError(f"QEMU check SVCS missing FAILED_UNITS/FAILED_LIST. Output:\n{output}")

    failed_count = int(count_str)
    failed_units = list_str.split()
    if failed_count != len(failed_units):
        raise RuntimeError(
            f"QEMU check SVCS mismatch FAILED_UNITS={failed_count} vs "
            f"FAILED_LIST={failed_units}. Output:\n{output}"
        )

    if failed_count == 0:
        has_pon = _extract_kv(output, "HAS_PON_BIN") == "1"
        active = _extract_kv(output, "POND_SVC_ACTIVE") or "absent"
        return [], (active if has_pon else "absent")

    has_pon = _extract_kv(output, "HAS_PON_BIN") == "1"
    svc_active = _extract_kv(output, "POND_SVC_ACTIVE")
    svc_status = _extract_kv(output, "POND_SVC_STATUS")
    svc_result = _extract_kv(output, "POND_SVC_RESULT")
    svc_nrestarts = _extract_kv(output, "POND_SVC_NRESTARTS")
    if (
        has_pon
        and failed_count == 1
        and failed_units == ["pond@line0.service"]
        and svc_status == "78"
        and svc_result == "exit-code"
        and svc_nrestarts == "0"
    ):
        return failed_units, f"{svc_active or 'failed'}:ex_config_78_no_restart"

    raise RuntimeError(
        f"QEMU check SVCS unexpected failed units={failed_units} "
        f"(HAS_PON_BIN={has_pon}, active={svc_active}, status={svc_status}, "
        f"result={svc_result}, nrestarts={svc_nrestarts}). Output:\n{output}"
    )


def run_qemu_acceptance(
    image_itb: Path,
    *,
    kernel_image: Path | None = None,
    initramfs_path: Path | None = None,
    test_upgrade: bool = True,
    timeout_sec: int = 240,
    work_dir: Path | None = None,
    min_reserve_lebs: int = DEFAULT_MIN_RESERVE_LEBS,
    simulate_uboot_full_data: bool = True,
) -> dict[str, Any]:
    """Boot a DROS FIT .itb in qemu-system-aarch64 via nandsim and verify runtime contracts."""
    image_itb = image_itb.resolve()
    if not image_itb.is_file():
        raise FileNotFoundError(f"FIT image not found: {image_itb}")

    temp_ctx: tempfile.TemporaryDirectory[str] | None = None
    if work_dir is None:
        temp_ctx = tempfile.TemporaryDirectory(prefix="dros-qemu-")
        active_work = Path(temp_ctx.name)
    else:
        active_work = work_dir.resolve()
        active_work.mkdir(parents=True, exist_ok=True)

    try:
        if kernel_image is None or initramfs_path is None:
            ext_kernel, ext_initrd = _extract_boot_artifacts(image_itb, active_work / "boot")
            resolved_kernel = kernel_image.resolve() if kernel_image else ext_kernel
            resolved_initrd = initramfs_path.resolve() if initramfs_path else ext_initrd
        else:
            resolved_kernel = kernel_image.resolve()
            resolved_initrd = initramfs_path.resolve()

        v2_itb: Path | None = None
        v2_image_id = f"{image_itb.stem}-v2-upgrade-test"
        if test_upgrade:
            v2_itb = _build_v2_itb(image_itb, active_work / "v2", v2_image_id)

        log_path = active_work / "qemu-console.log"
        cmd = [
            "qemu-system-aarch64",
            "-M",
            "virt",
            "-cpu",
            "cortex-a53",
            "-m",
            "512M",
            "-nographic",
            "-no-reboot",
            "-kernel",
            str(resolved_kernel),
            "-initrd",
            str(resolved_initrd),
            "-drive",
            f"file={image_itb},if=virtio,format=raw,readonly=on",
        ]
        if v2_itb is not None:
            cmd.extend(["-drive", f"file={v2_itb},if=virtio,format=raw,readonly=on"])
        cmdline = "console=ttyAMA0 dros.nandsim_fit=/dev/vda"
        if simulate_uboot_full_data:
            cmdline += " dros.nandsim_uboot_full_data=1"
        cmd.extend(["-append", cmdline])

        results: dict[str, Any] = {
            "image": str(image_itb),
            "log_path": str(log_path),
            "test_upgrade": test_upgrade,
            "simulate_uboot_full_data": simulate_uboot_full_data,
            "checks": {},
        }

        with log_path.open("w", encoding="utf-8") as log_fh:
            log_fh.write("CMD: " + " ".join(cmd) + "\n\n")
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                bufsize=0,
            )
            con = _SerialConsole(proc, log_fh)
            try:
                _login_root(con)

                out = con.run_cmd("ps -p 1 -o comm=", "PID1", timeout=timeout_sec / 4)
                _assert_marker_contains(out, "PID1", "systemd")
                results["checks"]["pid1"] = "systemd"

                out = con.run_cmd("mount | grep -E 'overlay|ubifs|squashfs'", "MOUNTS")
                _assert_marker_contains(out, "MOUNTS", "type overlay")
                _assert_marker_contains(out, "MOUNTS", "type squashfs")
                _assert_marker_contains(out, "MOUNTS", "type ubifs")
                results["checks"]["overlay_mount"] = "ok"

                out = con.run_cmd(
                    "echo AVAIL_LEBS=$(cat /sys/class/ubi/ubi0/avail_eraseblocks); "
                    "ubinfo -a /dev/ubi0",
                    "UBI",
                )
                leb_match = re.search(r"AVAIL_LEBS=(\d+)", out)
                avail_lebs = int(leb_match.group(1)) if leb_match else -1
                if avail_lebs < min_reserve_lebs:
                    raise RuntimeError(
                        f"ubi0 avail_eraseblocks={avail_lebs} < required {min_reserve_lebs}"
                    )
                results["checks"]["avail_eraseblocks"] = avail_lebs

                con.run_cmd(
                    "for _ in $(seq 1 60); do "
                    '[ "$(systemctl is-active ssh || true)" = "active" ] && break; '
                    "sleep 1; done",
                    "WAIT_SSH",
                    timeout=90.0,
                )

                out = con.run_cmd(
                    "for s in systemd-networkd ssh nftables dnsmasq; do "
                    "echo SVC_${s}=$(systemctl is-active $s); done; "
                    "echo FAILED_UNITS=$(systemctl --failed --no-legend --plain | wc -l); "
                    "echo FAILED_LIST=$(systemctl --failed --no-legend --plain "
                    "| awk '{print $1}' | tr '\\n' ' '); "
                    "if [ -x /usr/sbin/pond ]; then "
                    "echo HAS_PON_BIN=1; "
                    "echo POND_SVC_ACTIVE=$(systemctl is-active pond@line0.service || true); "
                    "echo POND_SVC_STATUS=$(systemctl show -p ExecMainStatus --value "
                    "pond@line0.service); "
                    "echo POND_SVC_RESULT=$(systemctl show -p Result --value "
                    "pond@line0.service); "
                    "echo POND_SVC_NRESTARTS=$(systemctl show -p NRestarts --value "
                    "pond@line0.service); "
                    "else echo HAS_PON_BIN=0; fi; "
                    "grep -qi ':0035 ' /proc/net/udp /proc/net/udp6 2>/dev/null "
                    "&& echo DNS_PORT53=listening || echo DNS_PORT53=missing; "
                    "echo IPV4_FWD=$(cat /proc/sys/net/ipv4/ip_forward); "
                    "echo IPV6_FWD=$(cat /proc/sys/net/ipv6/conf/all/forwarding); "
                    "for i in wan pon0 lan1 lan2 lan3 lan4; do "
                    'ip link add "$i" type dummy 2>/dev/null || true; done; '
                    "nft -c -f /etc/nftables.conf && echo NFT_DRYRUN_PASS; "
                    "for i in wan pon0 lan1 lan2 lan3 lan4; do "
                    'ip link del "$i" 2>/dev/null || true; done',
                    "SVCS",
                )
                _assert_marker_contains(out, "SVCS", "SVC_systemd-networkd=active")
                _assert_marker_contains(out, "SVCS", "SVC_ssh=active")
                _assert_marker_contains(out, "SVCS", "SVC_nftables=active")
                _assert_marker_contains(out, "SVCS", "SVC_dnsmasq=active")
                failed_units, pond_boot_state = _evaluate_failed_units(out)
                _assert_marker_contains(out, "SVCS", "DNS_PORT53=listening")
                _assert_marker_contains(out, "SVCS", "IPV4_FWD=1")
                _assert_marker_contains(out, "SVCS", "IPV6_FWD=1")
                _assert_marker_contains(out, "SVCS", "NFT_DRYRUN_PASS")
                results["checks"]["services"] = "ok"
                results["checks"]["failed_units"] = failed_units
                results["checks"]["pond_boot_unit"] = pond_boot_state
                # DNS A localhost query over loopback, independent of WAN availability.
                con.run_cmd(
                    r"""timeout 5 bash -ec 'exec 3<>/dev/udp/127.0.0.1/53; """
                    r"""printf "\x11\x54\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00"""
                    r"""\x09localhost\x00\x00\x01\x00\x01" >&3; """
                    r"""dd bs=512 count=1 status=none <&3 | tail -c 4 | """
                    r"""od -An -tx1 | grep -q "7f 00 00 01"'""",
                    "DNS",
                )
                results["checks"]["dns"] = "ok"

                out = con.run_cmd(
                    "if [ -x /usr/sbin/pond ]; then "
                    "echo HAS_PON=1; "
                    "echo PON_SVC_ENABLED=$(systemctl is-enabled pond@line0.service); "
                    "/usr/sbin/pond --help >/dev/null && echo POND_OK; "
                    "/usr/sbin/ponctl --help >/dev/null && echo PONCTL_OK; "
                    "/usr/bin/pondctl --help >/dev/null && echo PONDCTL_LINK_OK; "
                    "rc=0; PON_DEV_WAIT_TIMEOUT=1 /usr/sbin/pond --config /etc/pon/pon.conf "
                    "--line line0 || rc=$?; "
                    'echo "POND_EXIT=$rc"; '
                    "else echo HAS_PON=0; fi",
                    "PON",
                )
                if "HAS_PON=1" in out:
                    _assert_marker_contains(out, "PON", "PON_SVC_ENABLED=enabled")
                    _assert_marker_contains(out, "PON", "POND_OK")
                    _assert_marker_contains(out, "PON", "PONCTL_OK")
                    _assert_marker_contains(out, "PON", "PONDCTL_LINK_OK")
                    _assert_marker_contains(out, "PON", "POND_EXIT=78")
                    results["checks"]["pon_tools"] = "ok"
                else:
                    results["checks"]["pon_tools"] = "skipped"

                out = con.run_cmd(
                    "apt-cache policy initramfs-overlay-ubi",
                    "APT_HOLD",
                )
                if not re.search(r"(?m)^\s*(?:\*{3}\s+)?\S+\s+-1\s*$", out):
                    raise RuntimeError(f"Missing APT priority: {out}")
                results["checks"]["apt_hold"] = "ok"

                if test_upgrade:
                    out = con.run_cmd(
                        "echo V1_ID=$(cat /etc/image-id); "
                        "printf 'router=ok\\n' >/etc/custom-router-test.conf; "
                        "printf 'stale\\n' >/usr/stale-upper-binary; "
                        "dd if=/dev/vdb of=/tmp/v2.itb bs=65536 status=none; "
                        "/usr/sbin/fit-sysupgrade --force /tmp/v2.itb; "
                        "echo SYSUPGRADE_RC=$?; "
                        "rm -f /tmp/v2.itb; "
                        "test -f /var/backups/apt-manual.list && echo APT_BACKUP=yes",
                        "UPGRADE",
                        timeout=120.0,
                    )
                    v1_match = re.search(r"V1_ID=([^\s]+)", out)
                    if not v1_match:
                        raise RuntimeError("Missing initial image ID")
                    v1_image_id = v1_match.group(1)
                    _assert_marker_contains(out, "UPGRADE", "SYSUPGRADE_RC=0")
                    _assert_marker_contains(out, "UPGRADE", "APT_BACKUP=yes")
                    results["checks"]["fit_sysupgrade"] = "ok"

                    # Helper snippet to inspect image-id inside current ubi0 "fit" volume.
                    inspect_cmd = (
                        "fid=''; "
                        "for d in /sys/class/ubi/ubi0_*; do "
                        '[ -r "$d/name" ] || continue; '
                        '[ "$(cat "$d/name")" = "fit" ] && fid="${d##*/ubi0_}"; done; '
                        'fblk="/dev/ubiblock0_${fid}"; '
                        "created=0; "
                        'if [ ! -b "$fblk" ]; then '
                        'ubiblock --create "/dev/ubi0_${fid}"; sleep 1; created=1; fi; '
                        'dd if="$fblk" of=/run/chk.hdr bs=4096 count=64 status=none; '
                        "rpos=$(fdtget -t u /run/chk.hdr /images/rootfs data-position); "
                        "rsz=$(fdtget -t u /run/chk.hdr /images/rootfs data-size); "
                        "mkdir -p /run/chk-rom; "
                        'clp=$(losetup -f --show -r -o "$rpos" --sizelimit "$rsz" "$fblk"); '
                        'mount -t squashfs -o ro "$clp" /run/chk-rom; '
                        "echo ACTIVE_FIT_ID=$(cat /run/chk-rom/etc/image-id); "
                        "umount /run/chk-rom; losetup -d \"$clp\"; "
                        'if [ "$created" -eq 1 ]; then '
                        'ubiblock --remove "/dev/ubi0_${fid}" || true; fi; '
                        "rm -rf /run/chk.hdr /run/chk-rom"
                    )

                    # Rollback 1: v2 -> v1
                    out = con.run_cmd(
                        f"fit-sysupgrade --force --rollback; echo RB1_RC=$?; {inspect_cmd}",
                        "ROLLBACK1",
                        timeout=90.0,
                    )
                    _assert_marker_contains(out, "ROLLBACK1", "RB1_RC=0")
                    _assert_marker_contains(out, "ROLLBACK1", f"ACTIVE_FIT_ID={v1_image_id}")

                    # Rollback 2: v1 -> v2 (restores v2 as active fit)
                    out = con.run_cmd(
                        f"fit-sysupgrade --force --rollback; echo RB2_RC=$?; {inspect_cmd}",
                        "ROLLBACK2",
                        timeout=90.0,
                    )
                    _assert_marker_contains(out, "ROLLBACK2", "RB2_RC=0")
                    _assert_marker_contains(out, "ROLLBACK2", f"ACTIVE_FIT_ID={v2_image_id}")
                    results["checks"]["rollback_roundtrip"] = "ok"

                    # Reconcile upperdir against v2 SquashFS (stage in /run tmpfs so Bookworm
                    # /tmp on overlay never recurses into itself).
                    out = con.run_cmd(
                        "fid=''; "
                        "for d in /sys/class/ubi/ubi0_*; do "
                        '[ -r "$d/name" ] || continue; '
                        '[ "$(cat "$d/name")" = "fit" ] && fid="${d##*/ubi0_}"; done; '
                        'ubiblock --create "/dev/ubi0_${fid}"; sleep 1; '
                        'fblk="/dev/ubiblock0_${fid}"; '
                        'dd if="$fblk" of=/run/v2.hdr bs=4096 count=64 status=none; '
                        "rpos=$(fdtget -t u /run/v2.hdr /images/rootfs data-position); "
                        "rsz=$(fdtget -t u /run/v2.hdr /images/rootfs data-size); "
                        "mkdir -p /run/v2-rom; "
                        'vlp=$(losetup -f --show -r -o "$rpos" --sizelimit "$rsz" "$fblk"); '
                        'mount -t squashfs -o ro "$vlp" /run/v2-rom; '
                        "rm -rf /run/ov-test && mkdir -p /run/ov-test/work; "
                        "cp -a /run/overlay/upper /run/ov-test/upper; "
                        "sed -n '/^preserve_sysupgrade_paths()/,/^main()/p' "
                        "/usr/share/initramfs-tools/scripts/local-bottom/overlay-ubi | "
                        "sed '$d' >/run/reconcile-fn.sh; "
                        "sh -eu -c '. /run/reconcile-fn.sh; "
                        "reconcile_upper_version /run/v2-rom /run/ov-test'; "
                        "echo RECON_ID=$(cat /run/ov-test/upper/.base-image-id); "
                        "echo RECON_CUSTOM=$(cat /run/ov-test/upper/etc/custom-router-test.conf); "
                        "test ! -e /run/ov-test/upper/usr/stale-upper-binary && "
                        "echo STALE_PURGED=yes || echo STALE_PURGED=no; "
                        "test -f /run/ov-test/upper/var/backups/apt-manual.list && "
                        "echo APT_PRESERVED=yes || echo APT_PRESERVED=no; "
                        "umount /run/v2-rom; losetup -d \"$vlp\"; "
                        'ubiblock --remove "/dev/ubi0_${fid}" || true; '
                        "rm -rf /run/v2.hdr /run/v2-rom /run/ov-test /run/reconcile-fn.sh",
                        "RECONCILE",
                        timeout=90.0,
                    )
                    _assert_marker_contains(out, "RECONCILE", f"RECON_ID={v2_image_id}")
                    _assert_marker_contains(out, "RECONCILE", "RECON_CUSTOM=router=ok")
                    _assert_marker_contains(out, "RECONCILE", "STALE_PURGED=yes")
                    _assert_marker_contains(out, "RECONCILE", "APT_PRESERVED=yes")
                    results["checks"]["reconcile_upper_version"] = "ok"

                con.send("poweroff -f\n")
                time.sleep(1.5)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
        return results
    finally:
        if temp_ctx is not None:
            temp_ctx.cleanup()
