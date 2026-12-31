"""Per-board Debian rootfs builder (mmdebstrap + trimming + SquashFS + FIT packing)."""

from __future__ import annotations

import hashlib
import os
import re
import shlex
import subprocess
from dataclasses import dataclass
from datetime import UTC, datetime
from pathlib import Path
from typing import Any

import yaml

from dros_build.fit_image import FitPackResult, pack_fit_image
from dros_build.loader import load_all_boards, load_matrix, load_upstreams
from dros_build.models import ResolvedBoard

DEBIAN_KEYRING = Path("/usr/share/keyrings/debian-archive-keyring.gpg")
NPU_FW_WIRED = "airoha-en7581-npu-firmware"
NPU_FW_MT7916 = "airoha-en7581-mt7916-npu-firmware"
KNOWN_LOCAL_DROS_PACKAGES = frozenset(
    {
        NPU_FW_WIRED,
        NPU_FW_MT7916,
        "airoha-pon-modules",
        "airoha-mt76-modules",
        "pon-userspace",
        "router-buttons",
        "initramfs-overlay-ubi",
        "fit-ubi-upgrade",
    }
)
MT7916_KEEP_FILES = ("mt7916_wa.bin", "mt7916_wm.bin", "mt7916_rom_patch.bin")
ENABLE_SERVICES = (
    "systemd-networkd.service",
    "systemd-timesyncd.service",
    "nftables.service",
    "ssh.service",
    "dnsmasq.service",
)


@dataclass(frozen=True)
class ImageBuildResult:
    board_id: str
    suite: str
    kernel_stream: str
    kernel_release: str
    image_id: str
    output_itb: Path
    squashfs_path: Path
    initramfs_path: Path
    fit_result: FitPackResult
    apt_packages: list[str]
    local_debs: list[Path]


def _load_suite_yaml(repo_root: Path, suite: str) -> dict[str, Any]:
    suite_path = repo_root / "suites" / suite / "suite.yaml"
    if not suite_path.is_file():
        raise FileNotFoundError(f"Suite config not found: {suite_path}")
    data = yaml.safe_load(suite_path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Expected YAML mapping in {suite_path}")
    return data


def _deb_package_name(deb_path: Path) -> str:
    res = subprocess.run(
        ["dpkg-deb", "-f", str(deb_path), "Package"],
        check=True,
        capture_output=True,
        text=True,
    )
    return res.stdout.strip()


def _detect_kernel_deb(kernel_deb_dir: Path, kernel_stream: str) -> tuple[Path, str]:
    candidates = list(kernel_deb_dir.glob(f"linux-image-{kernel_stream}.*.deb"))
    if not candidates:
        candidates = list(kernel_deb_dir.glob("linux-image-*.deb"))
    if not candidates:
        raise FileNotFoundError(f"No linux-image-*.deb found in {kernel_deb_dir}")
    candidates.sort(key=lambda p: tuple(int(n) for n in re.findall(r"\d+", p.name)))
    deb = candidates[-1]
    pkg_name = _deb_package_name(deb)
    prefix = "linux-image-"
    if not pkg_name.startswith(prefix):
        raise ValueError(f"Unexpected kernel package name: {pkg_name} ({deb})")
    return deb, pkg_name.removeprefix(prefix)


def select_board_packages(
    board: ResolvedBoard,
    suite_cfg: dict[str, Any],
    *,
    kernel_deb_dir: Path,
    userspace_deb_dir: Path,
    kernel_stream: str,
    include_sudo: bool,
) -> tuple[list[str], list[Path], str]:
    """Split suite + board packages into APT repo names and local .deb file paths."""
    if NPU_FW_WIRED in board.packages and NPU_FW_MT7916 in board.packages:
        raise ValueError(
            f"Board {board.id} requests mutually exclusive NPU firmware packages"
        )

    kernel_deb, kernel_release = _detect_kernel_deb(kernel_deb_dir, kernel_stream)

    local_deb_map: dict[str, Path] = {}
    for deb_dir in (kernel_deb_dir, userspace_deb_dir):
        if not deb_dir.is_dir():
            continue
        for deb_path in sorted(deb_dir.glob("*.deb")):
            pkg = _deb_package_name(deb_path)
            local_deb_map[pkg] = deb_path

    excluded = {str(p) for p in suite_cfg.get("excluded_packages", [])}
    pkg_map = {str(k): str(v) for k, v in suite_cfg.get("package_map", {}).items()}

    desired: list[str] = []
    for raw_pkg in (*suite_cfg.get("base_packages", []), *board.packages):
        mapped = pkg_map.get(str(raw_pkg), str(raw_pkg))
        if mapped in excluded or mapped in desired:
            continue
        desired.append(mapped)

    if include_sudo and "sudo" not in desired and "sudo" not in excluded:
        desired.append("sudo")
    for req_pkg in ("passwd", "login"):
        if req_pkg not in desired and req_pkg not in excluded:
            desired.append(req_pkg)

    apt_packages: list[str] = []
    local_debs: list[Path] = [kernel_deb]
    seen_local = {kernel_deb.resolve()}

    for pkg in desired:
        if pkg in local_deb_map:
            cand = local_deb_map[pkg].resolve()
            if cand not in seen_local:
                local_debs.append(cand)
                seen_local.add(cand)
        elif pkg in KNOWN_LOCAL_DROS_PACKAGES:
            raise FileNotFoundError(
                f"Required local DROS .deb package '{pkg}' not found in "
                f"{kernel_deb_dir} or {userspace_deb_dir} (run 'dros_build build kernel' "
                "and 'dros_build build packages' first)"
            )
        else:
            apt_packages.append(pkg)

    return apt_packages, local_debs, kernel_release


def _read_dpkgopts(repo_root: Path) -> list[str]:
    nodoc = repo_root / "suites" / "common" / "dpkg" / "dpkg.cfg.d" / "01nodoc"
    opts: list[str] = []
    if not nodoc.is_file():
        return opts
    for raw_line in nodoc.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        opts.append(f"--dpkgopt={line}")
    return opts


def _recompress_initramfs_xz(initramfs_path: Path, *, use_sudo: bool) -> None:
    """Ensure extracted initramfs uses XZ (CRC32) when chroot lacked xz-utils."""
    magic = initramfs_path.read_bytes()[:6]
    if magic == b"\xfd7zXZ\x00":
        return
    if magic[:2] != b"\x1f\x8b":
        return
    tmp_xz = initramfs_path.with_suffix(".xz.tmp")
    with tmp_xz.open("wb") as out_fh:
        gz = subprocess.Popen(
            ["gzip", "-dc", str(initramfs_path)],
            stdout=subprocess.PIPE,
        )
        try:
            xz = subprocess.run(
                ["xz", "-9", "--check=crc32", "-c"],
                stdin=gz.stdout,
                stdout=out_fh,
                check=True,
            )
            _ = xz
        finally:
            if gz.stdout is not None:
                gz.stdout.close()
        if gz.wait() != 0:
            raise RuntimeError(f"gzip decompression failed for {initramfs_path}")
    prefix = ["sudo"] if use_sudo else []
    subprocess.run([*prefix, "mv", "-f", str(tmp_xz), str(initramfs_path)], check=True)


def _render_setup_hook(repo_root: Path) -> str:
    common = repo_root / "suites" / "common"
    nodoc = common / "dpkg" / "dpkg.cfg.d" / "01nodoc"
    norecommends = common / "apt" / "apt.conf.d" / "01norecommends"
    compress_idx = common / "apt" / "apt.conf.d" / "02compress-indexes"
    return (
        'set -eu; root="$1"; '
        'mkdir -p "$root/etc/dpkg/dpkg.cfg.d" "$root/etc/apt/apt.conf.d"; '
        f"cp {shlex.quote(str(nodoc))} \"$root/etc/dpkg/dpkg.cfg.d/01nodoc\"; "
        f"cp {shlex.quote(str(norecommends))} \"$root/etc/apt/apt.conf.d/01norecommends\"; "
        f"cp {shlex.quote(str(compress_idx))} \"$root/etc/apt/apt.conf.d/02compress-indexes\""
    )


def _render_customize_script(
    repo_root: Path,
    board: ResolvedBoard,
    *,
    kernel_release: str,
    image_id: str,
    hostname: str,
    local_debs: list[Path],
    extracted_initramfs: Path,
    ssh_authorized_keys: str,
) -> str:
    q = shlex.quote
    common_systemd = repo_root / "suites" / "common" / "systemd"
    hold_kernel = repo_root / "suites" / "common" / "apt" / "preferences.d" / "00-hold-kernel"
    mt7916_fw_src = repo_root / "build" / "sources" / "linux-firmware" / "mediatek"
    prune_mt7916 = (
        "wifi-mt7916-wed" in board.capabilities or "firmware-mediatek" in board.packages
    )

    lines = [
        "#!/bin/sh",
        "set -eu",
        'ROOT="$1"',
        "",
        "# 1. Install systemd volatile journal & hardware watchdog configs.",
        'mkdir -p "$ROOT/etc/systemd"',
        f'cp -r --no-preserve=ownership {q(str(common_systemd))}/. "$ROOT/etc/systemd/"',
        "",
        "# 2. Pre-configure compact XZ initramfs before linux-image postinst runs.",
        'mkdir -p "$ROOT/etc/initramfs-tools"',
        'if [ -f "$ROOT/etc/initramfs-tools/initramfs.conf" ]; then',
        '  if grep -q "^COMPRESS=" "$ROOT/etc/initramfs-tools/initramfs.conf"; then',
        '    sed -i "s/^COMPRESS=.*/COMPRESS=xz/" "$ROOT/etc/initramfs-tools/initramfs.conf"',
        "  else",
        '    printf "\\nCOMPRESS=xz\\n" >>"$ROOT/etc/initramfs-tools/initramfs.conf"',
        "  fi",
        '  if grep -q "^MODULES=" "$ROOT/etc/initramfs-tools/initramfs.conf"; then',
        '    sed -i "s/^MODULES=.*/MODULES=list/" "$ROOT/etc/initramfs-tools/initramfs.conf"',
        "  else",
        '    printf "MODULES=list\\n" >>"$ROOT/etc/initramfs-tools/initramfs.conf"',
        "  fi",
        "else",
        '  printf "MODULES=list\\nBUSYBOX=y\\nCOMPRESS=xz\\n" '
        '>"$ROOT/etc/initramfs-tools/initramfs.conf"',
        "fi",
        "",
        "# 3. Install local kernel, kmod, firmware, and DROS userspace .debs.",
        'mkdir -p "$ROOT/tmp/dros-debs"',
    ]
    for deb in local_debs:
        lines.append(f'cp {q(str(deb))} "$ROOT/tmp/dros-debs/"')
    lines.extend(
        [
            'chroot "$ROOT" sh -c \'DEBIAN_FRONTEND=noninteractive INITRD=No '
            "dpkg -i /tmp/dros-debs/*.deb'",
            'chroot "$ROOT" env DEBIAN_FRONTEND=noninteractive INITRD=No dpkg --configure -a',
            'rm -rf "$ROOT/tmp/dros-debs"',
            "",
            "# 4. Apply kernel/kmod/overlay APT pin hold AFTER local .debs are installed.",
            'mkdir -p "$ROOT/etc/apt/preferences.d"',
            f'cp --no-preserve=ownership {q(str(hold_kernel))} '
            '"$ROOT/etc/apt/preferences.d/00-hold-kernel"',
            "",
        ]
    )

    if prune_mt7916:
        keep_expr = " -o ".join(f"-name {q(name)}" for name in MT7916_KEEP_FILES)
        lines.extend(
            [
                "# 5. Prune unrelated MediaTek firmware, keeping only MT7916 blobs.",
                'mkdir -p "$ROOT/lib/firmware/mediatek"',
                'find "$ROOT/lib/firmware/mediatek" -mindepth 1 -maxdepth 1 '
                f"! \\( {keep_expr} \\) -exec rm -rf {{}} +",
            ]
        )
        for fw_name in MT7916_KEEP_FILES:
            src_fw = mt7916_fw_src / fw_name
            lines.append(
                f'cp --no-preserve=ownership {q(str(src_fw))} '
                f'"$ROOT/lib/firmware/mediatek/{fw_name}"'
            )
            lines.append(f'test -s "$ROOT/lib/firmware/mediatek/{fw_name}"')
        lines.append("")

    lines.append("# 6. Apply board-enabled feature rootfs overlays.")
    for rdir in board.rootfs_dirs:
        lines.append(f'cp -r --no-preserve=ownership {q(str(rdir))}/. "$ROOT/"')
    lines.append("")

    lines.extend(
        [
            "# 7. Hostname, /etc/hosts, and immutable /etc/image-id.",
            f'printf "%s\\n" {q(hostname)} >"$ROOT/etc/hostname"',
            'if [ -f "$ROOT/etc/hosts" ]; then',
            f'  grep -q {q(hostname)} "$ROOT/etc/hosts" || '
            f'printf "127.0.1.1\\t%s\\n" {q(hostname)} >>"$ROOT/etc/hosts"',
            "else",
            f'  printf "127.0.0.1\\tlocalhost\\n127.0.1.1\\t%s\\n" {q(hostname)} '
            '>"$ROOT/etc/hosts"',
            "fi",
            f'printf "%s\\n" {q(image_id)} >"$ROOT/etc/image-id"',
            "",
            "# 8. Headless SSH provisioning.",
            'rm -f "$ROOT"/etc/ssh/ssh_host_*',
            'mkdir -p "$ROOT/etc/dnsmasq.d"',
            'touch "$ROOT/etc/dros-root-only"',
            'chroot "$ROOT" apt-mark showmanual | '
            'LC_ALL=C sort -u >"$ROOT/usr/lib/dros-base-packages"',
            'mkdir -p "$ROOT/etc/ssh/sshd_config.d"',
        ]
    )

    if ssh_authorized_keys.strip():
        keys = ssh_authorized_keys.strip()
        lines.extend(
            [
                'mkdir -p "$ROOT/root/.ssh"',
                'chmod 0700 "$ROOT/root/.ssh"',
                f'printf "%s\\n" {q(keys)} >"$ROOT/root/.ssh/authorized_keys"',
                'chmod 0600 "$ROOT/root/.ssh/authorized_keys"',
                'chroot "$ROOT" chown -R root:root /root/.ssh',
                'cat >"$ROOT/etc/ssh/sshd_config.d/10-dros-auth.conf" <<\'EOF\'',
                "PasswordAuthentication no",
                "KbdInteractiveAuthentication no",
                "PermitRootLogin prohibit-password",
                "EOF",
            ]
        )
    else:
        lines.extend(
            [
                'chroot "$ROOT" passwd -d root',
                'chroot "$ROOT" chage -d 0 root',
                'cat >"$ROOT/etc/ssh/sshd_config.d/10-dros-auth.conf" <<\'EOF\'',
                "PermitRootLogin yes",
                "PasswordAuthentication yes",
                "PermitEmptyPasswords no",
                "EOF",
                # Match blocks must follow all global directives, not be in an early Include.
                'cat >>"$ROOT/etc/ssh/sshd_config" <<\'EOF\'',
                "",
                "Match User root LocalAddress 192.168.1.1 Address 192.168.1.0/24",
                "    PermitEmptyPasswords yes",
                "EOF",
            ]
        )

    resolved_services: list[str] = list(ENABLE_SERVICES)
    for svc in board.enable_services:
        if svc not in resolved_services:
            resolved_services.append(svc)
    services_arg = " ".join(q(svc) for svc in resolved_services)
    lines.extend(
        [
            "",
            "# 9. Enable core and board-feature router services.",
            f'chroot "$ROOT" systemctl enable {services_arg}',
            "",
            "# 10. Rebuild compact XZ initramfs, extract it, and drop /boot blobs from SquashFS.",
            f'if [ -f "$ROOT/boot/initrd.img-{kernel_release}" ]; then',
            f'  chroot "$ROOT" update-initramfs -u -k {q(kernel_release)}',
            "else",
            f'  chroot "$ROOT" update-initramfs -c -k {q(kernel_release)}',
            "fi",
            f'cp "$ROOT/boot/initrd.img-{kernel_release}" {q(str(extracted_initramfs))}',
            'rm -f "$ROOT"/boot/vmlinuz-* "$ROOT"/boot/initrd.img-*',
            "",
            "# 11. In-chroot verification gates.",
            'audit_out="$(chroot "$ROOT" dpkg --audit)"',
            'if [ -n "$audit_out" ]; then',
            '  printf "ERROR: dpkg --audit non-empty:\\n%s\\n" "$audit_out" >&2',
            "  exit 1",
            "fi",
            'if ls "$ROOT"/usr/bin/python* >/dev/null 2>&1; then',
            '  printf "ERROR: forbidden /usr/bin/python* present in target rootfs\\n" >&2',
            "  exit 1",
            "fi",
            'for forbidden in /etc/dros /etc/config /etc/board.json /etc/airoha-pon; do',
            '  if [ -e "$ROOT$forbidden" ]; then',
            '    printf "ERROR: forbidden path %s present in target rootfs\\n" "$forbidden" >&2',
            "    exit 1",
            "  fi",
            "done",
            'if chroot "$ROOT" dpkg-query -W -f=\'${Status}\\n\' systemd-resolved 2>/dev/null '
            '| grep -q "install ok installed"; then',
            '  printf "ERROR: forbidden package systemd-resolved is installed\\n" >&2',
            "  exit 1",
            "fi",
            "",
            "# 12. Sanitize build-host /etc/resolv.conf, enforce 01nodoc trim, and clean caches.",
            'cat >"$ROOT/etc/resolv.conf" <<\'EOF\'',
            "# Populated dynamically by pppd (usepeerdns) or "
            "systemd-networkd (networkd-resolvconf).",
            "# Static upstream resolvers may also be configured here or in /etc/dnsmasq.d/*.conf.",
            "EOF",
            'find "$ROOT/usr/share/doc" -type f ! -name copyright -delete 2>/dev/null || true',
            'find "$ROOT/usr/share/doc" -mindepth 2 -type d -empty -delete 2>/dev/null || true',
            'rm -rf "$ROOT"/usr/share/man/* "$ROOT"/usr/share/info/* '
            '"$ROOT"/usr/share/lintian/* "$ROOT"/usr/share/linda/* '
            '"$ROOT"/usr/include/* "$ROOT"/usr/lib/*/lib*.a "$ROOT"/usr/lib/lib*.a',
            'find "$ROOT/usr/share/locale" -mindepth 1 -maxdepth 1 '
            '! -name locale.alias ! -name C.UTF-8 -exec rm -rf {} + 2>/dev/null || true',
            'rm -rf "$ROOT"/var/lib/apt/lists/* "$ROOT"/var/cache/apt/pkgcache.bin '
            '"$ROOT"/var/cache/apt/srcpkgcache.bin "$ROOT"/var/cache/apt/archives/*.deb '
            '"$ROOT"/var/cache/apt/archives/partial/* "$ROOT"/tmp/*',
            'find "$ROOT/var/log" -type f -exec rm -f {} + 2>/dev/null || true',
            'mkdir -p "$ROOT/var/lib/apt/lists/partial" "$ROOT/var/cache/apt/archives/partial"',
            "",
        ]
    )
    return "\n".join(lines)


def _default_image_id(suite: str, kernel_stream: str, board_id: str) -> str:
    stamp = datetime.now(tz=UTC).strftime("%Y%m%dT%H%M%SZ")
    return f"{suite}-{kernel_stream}-{board_id}-{stamp}"


def _sanitize_hostname(board_id: str) -> str:
    return re.sub(r"[^a-zA-Z0-9-]", "-", board_id).strip("-").lower() or "dros"


def build_board_image(
    repo_root: Path,
    board_id: str,
    suite: str,
    *,
    kernel_stream: str = "6.18",
    kernel_artifacts_dir: Path | None = None,
    kernel_deb_dir: Path | None = None,
    userspace_deb_dir: Path | None = None,
    out_dir: Path | None = None,
    image_id: str | None = None,
    ssh_authorized_keys: str | None = None,
    output_name: str | None = None,
    use_sudo: bool = True,
) -> ImageBuildResult:
    """Build a complete Debian arm64 rootfs, SquashFS, and external-static FIT .itb."""
    repo_root = repo_root.resolve()
    boards = load_all_boards(repo_root)
    if board_id not in boards:
        raise KeyError(f"Unknown board ID: {board_id}")
    board = boards[board_id]
    suite_cfg = _load_suite_yaml(repo_root, suite)
    matrix = load_matrix(repo_root)

    k_artifacts = (kernel_artifacts_dir or (repo_root / "build" / "kernel" / "artifacts")).resolve()
    k_debs = (kernel_deb_dir or (repo_root / "build" / "debs" / "kernel")).resolve()
    u_debs = (userspace_deb_dir or (repo_root / "build" / "debs" / "userspace")).resolve()
    final_out_dir = (out_dir or (repo_root / "out")).resolve()

    raw_kernel = k_artifacts / "Image"
    kernel_gz = k_artifacts / "Image.gz"
    dtb_path = k_artifacts / board.dtb
    for path in (raw_kernel, kernel_gz, dtb_path):
        if not path.is_file():
            raise FileNotFoundError(f"Required kernel artifact missing: {path}")

    if "wifi-mt7916-wed" in board.capabilities:
        hashes = load_upstreams(repo_root)["upstreams"]["linux-firmware"]["files"]
        for name in MT7916_KEEP_FILES:
            relative = f"mediatek/{name}"
            source = repo_root / "build/sources/linux-firmware" / relative
            if hashlib.sha256(source.read_bytes()).hexdigest() != hashes[relative]:
                raise ValueError(f"Firmware checksum mismatch: {relative}")

    keys_val = (
        os.environ.get("SSH_AUTHORIZED_KEYS", "")
        if ssh_authorized_keys is None
        else ssh_authorized_keys
    )
    apt_packages, local_debs, kernel_release = select_board_packages(
        board,
        suite_cfg,
        kernel_deb_dir=k_debs,
        userspace_deb_dir=u_debs,
        kernel_stream=kernel_stream,
        include_sudo=False,
    )

    resolved_image_id = image_id or _default_image_id(suite, kernel_stream, board.id)
    hostname = _sanitize_hostname(board.id)

    work_dir = (repo_root / "build" / "rootfs" / f"{suite}-{kernel_stream}-{board.id}").resolve()
    rootfs_dir = work_dir / "rootfs"
    initramfs_path = work_dir / "initramfs.cpio.xz"
    squashfs_path = work_dir / "rootfs.squashfs"
    customize_script = work_dir / "customize.sh"

    need_sudo = use_sudo and os.geteuid() != 0
    prefix = ["sudo"] if need_sudo else []
    if work_dir.exists():
        subprocess.run([*prefix, "rm", "-rf", str(work_dir)], check=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    customize_script.write_text(
        _render_customize_script(
            repo_root,
            board,
            kernel_release=kernel_release,
            image_id=resolved_image_id,
            hostname=hostname,
            local_debs=local_debs,
            extracted_initramfs=initramfs_path,
            ssh_authorized_keys=keys_val,
        ),
        encoding="utf-8",
    )
    os.chmod(customize_script, 0o755)

    codename = str(suite_cfg["codename"])
    components = " ".join(str(c) for c in suite_cfg.get("components", ["main"]))
    mirrors = suite_cfg["mirrors"]
    mirror_lines = [
        f"deb {mirrors['main']} {codename} {components}",
        f"deb {mirrors['security']} {codename}-security {components}",
    ]

    variant = str(suite_cfg.get("mmdebstrap_variant", "apt"))
    merged_usr_hook = Path("/usr/share/mmdebstrap/hooks/merged-usr")
    cmd = [
        *prefix,
        "mmdebstrap",
        "--architectures=arm64",
        f"--variant={variant}",
        f"--keyring={DEBIAN_KEYRING}",
        *_read_dpkgopts(repo_root),
        f"--include={','.join(apt_packages)}",
        f"--setup-hook={_render_setup_hook(repo_root)}",
        f"--customize-hook={shlex.quote(str(customize_script))} \"$1\"",
    ]
    if codename == "bookworm" and merged_usr_hook.is_dir():
        cmd.append(f"--hook-dir={merged_usr_hook}")
    cmd.extend([codename, str(rootfs_dir), *mirror_lines])
    subprocess.run(cmd, check=True)

    if need_sudo:
        owner = f"{os.getuid()}:{os.getgid()}"
        subprocess.run(["sudo", "chown", owner, str(initramfs_path)], check=True)
    _recompress_initramfs_xz(initramfs_path, use_sudo=False)

    if squashfs_path.exists():
        subprocess.run([*prefix, "rm", "-f", str(squashfs_path)], check=True)
    subprocess.run(
        [
            *prefix,
            "mksquashfs",
            str(rootfs_dir),
            str(squashfs_path),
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
    if need_sudo:
        owner = f"{os.getuid()}:{os.getgid()}"
        subprocess.run(
            ["sudo", "chown", owner, str(squashfs_path), str(initramfs_path)],
            check=True,
        )

    out_filename = output_name or f"dros-{suite}-{kernel_stream}-{board.id}.itb"
    output_itb = final_out_dir / out_filename
    fit_result = pack_fit_image(
        board,
        kernel_gz_path=kernel_gz,
        raw_kernel_path=raw_kernel,
        dtb_path=dtb_path,
        initramfs_path=initramfs_path,
        rootfs_squashfs_path=squashfs_path,
        output_itb=output_itb,
        stage_dir=work_dir / "fit-stage",
        max_fit_mib=min(board.max_fit_size_mib, matrix.gates.max_fit_size_mib),
        max_kernel_mib=min(
            board.max_uncompressed_kernel_mib,
            matrix.gates.max_uncompressed_kernel_mib,
        ),
    )

    return ImageBuildResult(
        board_id=board.id,
        suite=suite,
        kernel_stream=kernel_stream,
        kernel_release=kernel_release,
        image_id=resolved_image_id,
        output_itb=fit_result.output_path,
        squashfs_path=squashfs_path,
        initramfs_path=initramfs_path,
        fit_result=fit_result,
        apt_packages=apt_packages,
        local_debs=local_debs,
    )
