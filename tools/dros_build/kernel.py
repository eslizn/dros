"""ARM64 kernel, out-of-tree driver, and NPU firmware Debian package builder."""

from __future__ import annotations

import hashlib
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any

import yaml

from dros_build.loader import (
    load_all_boards,
    load_features,
    load_matrix,
    load_upstreams,
    stream_patch_dir,
)

DEFAULT_KERNEL_VERSION = "6.18.71"


def resolve_locked_kernel_version(repo_root: Path, kernel_stream: str = "6.18") -> str:
    """Resolve the pinned kernel version for a matrix stream from upstreams.lock.yaml."""
    matrix = load_matrix(repo_root)
    lock = load_upstreams(repo_root)
    upstreams = lock.get("upstreams", {})
    for stream in matrix.kernel_streams:
        if stream.id == kernel_stream:
            version = upstreams.get(stream.upstream, {}).get("version")
            if version:
                return str(version)
    raise ValueError(f"Missing locked kernel version for {kernel_stream}")


DEFAULT_LOCALVERSION = "-dros-an7581"
DEFAULT_CROSS_COMPILE = "aarch64-linux-gnu-"
DEFAULT_ARCH = "arm64"
DEFAULT_PATCH_LAYERS = ("00-mainline-backports", "10-openwrt-bsp", "20-custom")
MAX_UNCOMPRESSED_KERNEL_BYTES = 36 * 1024 * 1024  # 37,748,736 bytes
FW_PKG_DATE = "20261228"
WIRED_NPU_FW_VERSION = f"{FW_PKG_DATE}-1"
MT7916_NPU_FW_VERSION = f"{FW_PKG_DATE}-5"


def _run(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    capture: bool = False,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd) if cwd else None,
        env=env,
        check=True,
        text=True,
        capture_output=capture,
    )


def _sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _find_tool(name: str, fallback: str | None = None) -> str:
    found = shutil.which(name)
    if found:
        return found
    if fallback and Path(fallback).is_file():
        return fallback
    raise FileNotFoundError(f"Required host tool not found: {name}")


def _kernel_make_env(base_env: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ if base_env is None else base_env)
    # Keep kernel release strings deterministic regardless of git state.
    env["KBUILD_BUILD_TIMESTAMP"] = env.get(
        "KBUILD_BUILD_TIMESTAMP", "Mon Dec 28 00:00:00 UTC 2026"
    )
    env["KBUILD_BUILD_USER"] = env.get("KBUILD_BUILD_USER", "dros")
    env["KBUILD_BUILD_HOST"] = env.get("KBUILD_BUILD_HOST", "buildhost")
    return env


def _write_deb_control(control_path: Path, fields: dict[str, str]) -> None:
    control_path.parent.mkdir(parents=True, exist_ok=True)
    lines = [f"{key}: {value}" for key, value in fields.items()]
    control_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def _write_exec_script(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    path.chmod(0o755)


def _build_deb(pkgroot: Path, out_deb: Path) -> Path:
    out_deb.parent.mkdir(parents=True, exist_ok=True)
    if out_deb.exists():
        out_deb.unlink()
    _run(["dpkg-deb", "--root-owner-group", "-Zxz", "--build", str(pkgroot), str(out_deb)])
    return out_deb


def _strip_kernel_module(ko_path: Path, cross_compile: str) -> None:
    strip_bin = _find_tool(f"{cross_compile}strip")
    _run([strip_bin, "--strip-unneeded", str(ko_path)])


def _apply_patch_file(kernel_src: Path, patch_file: Path) -> None:
    # Run patch with --fuzz=0 and --batch so any offset/fuzz fails loudly instead of silently.
    _run(
        ["patch", "-p1", "--fuzz=0", "--batch", "--forward", "-i", str(patch_file.resolve())],
        cwd=kernel_src,
    )


def apply_patch_queue(kernel_src: Path, patch_root: Path) -> int:
    """Apply 3-layer zero-fuzz patches in strict layer and lexicographical order."""
    applied = 0
    for layer in DEFAULT_PATCH_LAYERS:
        layer_dir = patch_root / layer
        if not layer_dir.is_dir():
            continue
        for patch_file in sorted(layer_dir.glob("*.patch")):
            _apply_patch_file(kernel_src, patch_file)
            applied += 1
    return applied


def _target_inputs(
    repo_root: Path, selected: str | None = None,
) -> tuple[str, Path, dict[str, Any], tuple[str, ...]]:
    boards = load_all_boards(repo_root)
    enabled = [boards[b.id] for b in load_matrix(repo_root).boards if b.enabled]
    if selected is not None:
        enabled = [b for b in enabled if f"{b.target_family}/{b.target_subtarget}" == selected]
    targets = {f"{b.target_family}/{b.target_subtarget}" for b in enabled}
    if len(targets) != 1:
        raise ValueError("Select one enabled BSP with --target")
    target = targets.pop()
    base = repo_root / "targets" / target
    config = yaml.safe_load((base / "target.yaml").read_text())
    if config["family"] != "airoha":
        raise ValueError("Only the Airoha out-of-tree module backend is available")
    return target, base, config, tuple(sorted({b.dtb for b in enabled}))


def _source_stamp(tarball: Path, patch_root: Path, dts: Path, dtbs: tuple[str, ...]) -> str:
    digest = hashlib.sha256(repr((dtbs, str(patch_root), _sha256(tarball))).encode())
    for directory in (patch_root, dts):
        for path in sorted(directory.rglob("*")):
            if path.is_file():
                digest.update(str(path.relative_to(directory)).encode())
                digest.update(_sha256(path).encode())
    return digest.hexdigest() + "\n"


def copy_target_dts(dts_src_dir: Path, kernel_src: Path) -> list[str]:
    """Copy target DTS/DTSI/DTSO/header files into arch/arm64/boot/dts/airoha/."""
    dts_dest_dir = kernel_src / "arch" / "arm64" / "boot" / "dts" / "airoha"
    dts_dest_dir.mkdir(parents=True, exist_ok=True)
    copied: list[str] = []
    allowed_suffixes = {".dts", ".dtsi", ".dtso", ".h"}
    for entry in sorted(dts_src_dir.iterdir()):
        if entry.is_file() and entry.suffix in allowed_suffixes:
            shutil.copy2(entry, dts_dest_dir / entry.name)
            copied.append(entry.name)
    return copied


def prepare_kernel_source(
    repo_root: Path,
    *,
    kernel_version: str = DEFAULT_KERNEL_VERSION,
    kernel_stream: str = "6.18",
    force: bool = False,
    target: str | None = None,
) -> Path:
    """Extract Linux tarball, apply 3-layer patches, and copy target DTS files."""
    repo_root = repo_root.resolve()
    tarball = repo_root / "build" / "sources" / f"linux-{kernel_version}.tar.xz"
    if not tarball.is_file():
        raise FileNotFoundError(f"Kernel tarball not found: {tarball}")

    kernel_build_root = repo_root / "build" / "kernel"
    kernel_build_root.mkdir(parents=True, exist_ok=True)
    kernel_src = kernel_build_root / f"linux-{kernel_version}"
    stamp = kernel_src / ".dros-prepared"

    target, target_dir, config, dtbs = _target_inputs(repo_root, target)
    patch_root = stream_patch_dir(repo_root, target, kernel_stream)
    if not any(patch_root.glob("*/*.patch")):
        raise ValueError(f"Missing or empty patch queue: {patch_root}")
    dts = target_dir / config["dts_dir"]
    fingerprint = _source_stamp(tarball, patch_root, dts, dtbs)
    if not force and stamp.is_file() and stamp.read_text() == fingerprint:
        return kernel_src

    if kernel_src.exists():
        shutil.rmtree(kernel_src)

    _run(["tar", "-xJf", str(tarball), "-C", str(kernel_build_root)])
    if not kernel_src.is_dir():
        raise RuntimeError(f"Expected extracted source directory missing: {kernel_src}")

    apply_patch_queue(kernel_src, patch_root)
    copy_target_dts(dts, kernel_src)
    makefile = kernel_src / "arch/arm64/boot/dts/airoha/Makefile"
    existing = makefile.read_text().split()
    with makefile.open("a") as fh:
        for dtb in dtbs:
            if not re.fullmatch(r"[a-zA-Z0-9_.-]+\.dtb", dtb):
                raise ValueError(f"Invalid DTB: {dtb}")
            if dtb not in existing:
                fh.write(f"\ndtb-$(CONFIG_ARCH_AIROHA) += {dtb}\n")
    (kernel_src / ".scmversion").write_text("", encoding="utf-8")
    stamp.write_text(fingerprint)
    return kernel_src


def _collect_feature_kconfig_fragments(repo_root: Path) -> str:
    features = load_features(repo_root)
    chunks: list[str] = []
    for fid in sorted(features):
        spec = features[fid]
        # Merge default-enabled feature fragments (and voip PCM symbols are already in base.config)
        # so one shared 6.18 kernel serves every AN7581 board variant.
        if spec.enabled_by_default and spec.kconfig_fragment.strip():
            chunks.append(f"# feature: {fid}\n{spec.kconfig_fragment.strip()}")
    return "\n\n".join(chunks) + ("\n" if chunks else "")


def _parse_kconfig(config_path: Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for line in config_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith("# ") and line.endswith(" is not set"):
            sym = line[2 : -len(" is not set")]
            values[sym] = "n"
        elif "=" in line and not line.startswith("#"):
            key, val = line.split("=", 1)
            values[key.strip()] = val.strip()
    return values


def _assert_kconfig_invariants(config_path: Path) -> None:
    cfg = _parse_kconfig(config_path)
    if cfg.get("CONFIG_CRYPTO_DEV_SAFEXCEL", "n") != "n":
        raise RuntimeError(
            "CONFIG_CRYPTO_DEV_SAFEXCEL must be disabled to avoid DMA priority inversion"
        )
    if cfg.get("CONFIG_DEBUG_INFO_NONE") != "y":
        raise RuntimeError("CONFIG_DEBUG_INFO_NONE=y is required to stay under 36 MiB Image gate")
    required_symbols = (
        "CONFIG_ARCH_AIROHA",
        "CONFIG_MTD_UBI_BLOCK",
        "CONFIG_BLK_DEV_LOOP",
        "CONFIG_SQUASHFS_XZ",
        "CONFIG_UBIFS_FS_ZSTD",
        "CONFIG_OVERLAY_FS",
        "CONFIG_NET_AIROHA",
        "CONFIG_NET_AIROHA_NPU",
        "CONFIG_NET_AIROHA_SOC_WED",
        "CONFIG_NET_MEDIATEK_WED_COMMON",
        "CONFIG_PCS_AIROHA_AN7581",
        "CONFIG_NFT_FLOW_OFFLOAD",
        "CONFIG_NFT_FIB_INET",
        "CONFIG_WIREGUARD",
        "CONFIG_USB_RTL8152",
        "CONFIG_USB_NET_CDCETHER",
        "CONFIG_USB_NET_CDC_NCM",
        "CONFIG_USB_NET_RNDIS_HOST",
        "CONFIG_NTFS3_FS",
        "CONFIG_MTD_NAND_NANDSIM",
        "CONFIG_THERMAL",
        "CONFIG_AIROHA_THERMAL",
        "CONFIG_HWMON",
        "CONFIG_THERMAL_HWMON",
        "CONFIG_INPUT_EVDEV",
        "CONFIG_KEYBOARD_GPIO",
        "CONFIG_LEDS_GPIO",
        "CONFIG_LEDS_TRIGGER_TIMER",
    )
    missing = [sym for sym in required_symbols if cfg.get(sym) not in ("y", "m")]
    if missing:
        raise RuntimeError(f"Required kernel config symbols not enabled: {missing}")


def _unused_defconfig_disables(
    config_path: Path, keep_symbols: set[str] | None = None
) -> list[str]:
    keep_arch = {"CONFIG_ARCH_AIROHA", "CONFIG_ARCH_VIRT"}
    keep_net_vendor = {"CONFIG_NET_VENDOR_AIROHA"}
    keep_net_dsa = {
        "CONFIG_NET_DSA",
        "CONFIG_NET_DSA_MT7530",
        "CONFIG_NET_DSA_MT7530_MMIO",
        "CONFIG_NET_DSA_TAG_MTK",
    }
    keep_snd_soc = {
        "CONFIG_SND_SOC",
        "CONFIG_SND_SOC_AN7581_PCM",
        "CONFIG_SND_SOC_SIMPLE_CARD",
        "CONFIG_SND_SOC_SIMPLE_CARD_UTILS",
        "CONFIG_SND_SOC_GENERIC_DMAENGINE_PCM",
        "CONFIG_SND_SOC_SDCA_OPTIONAL",
    }
    explicit_disables = (
        "CONFIG_ACPI",
        "CONFIG_XEN",
        "CONFIG_ATA",
        "CONFIG_MMC",
        "CONFIG_MD",
        "CONFIG_BLK_DEV_DM",
        "CONFIG_BLK_DEV_MD",
        "CONFIG_IIO",
        "CONFIG_EDAC",
        "CONFIG_MEDIA_SUPPORT",
        "CONFIG_MEDIA_CEC_SUPPORT",
        "CONFIG_RC_CORE",
        "CONFIG_CAN",
        "CONFIG_IP_VS",
        "CONFIG_FUSE_FS",
        "CONFIG_MSDOS_FS",
        "CONFIG_EXT2_FS",
        "CONFIG_EXT3_FS",
        "CONFIG_NETWORK_FILESYSTEMS",
        "CONFIG_KEXEC",
        "CONFIG_KEXEC_FILE",
        "CONFIG_CRASH_DUMP",
        "CONFIG_HIBERNATION",
        "CONFIG_NUMA",
        "CONFIG_VIRTUALIZATION",
        "CONFIG_VIRT_DRIVERS",
        "CONFIG_VFIO",
        "CONFIG_UIO",
        "CONFIG_TCG_TPM",
        "CONFIG_PSTORE",
        "CONFIG_AUDIT",
        "CONFIG_FB",
        "CONFIG_BACKLIGHT_CLASS_DEVICE",
        "CONFIG_HID",
        "CONFIG_INPUT_TOUCHSCREEN",
        "CONFIG_INPUT_TABLET",
        "CONFIG_INPUT_JOYSTICK",
        "CONFIG_INPUT_MISC",
        "CONFIG_USB_DWC2",
        "CONFIG_USB_DWC3",
        "CONFIG_USB_MUSB_HDRC",
        "CONFIG_USB_EHCI_HCD",
        "CONFIG_USB_OHCI_HCD",
        "CONFIG_USB_SERIAL",
        "CONFIG_USB_CHIPIDEA",
        "CONFIG_USB_ISP1760",
        "CONFIG_USB_ROLE_SWITCH",
        "CONFIG_USB_TYPEC",
        "CONFIG_NVME_CORE",
        "CONFIG_BLK_DEV_NVME",
        "CONFIG_SCSI_LOWLEVEL",
        "CONFIG_SND_HDA",
        "CONFIG_SND_USB",
        "CONFIG_SND_PCI",
        "CONFIG_SND_DRIVERS",
        "CONFIG_SND_SPI",
        "CONFIG_SND_COMPRESS_OFFLOAD",
        "CONFIG_CRYPTO_HW",
        "CONFIG_OPENVSWITCH",
        "CONFIG_TIPC",
        "CONFIG_SCTP",
        "CONFIG_RDS",
        "CONFIG_L2TP",
        "CONFIG_BATMAN_ADV",
        "CONFIG_RTC_CLASS",
        "CONFIG_PM_SLEEP",
        "CONFIG_SUSPEND",
        "CONFIG_BLK_DEV_NBD",
        "CONFIG_BLK_DEV_RAM",
        "CONFIG_BLK_DEV_RBD",
        "CONFIG_BLK_DEV_DRBD",
        "CONFIG_PARAVIRT",
        "CONFIG_ARM_SMMU",
        "CONFIG_ARM_SMMU_V3",
        "CONFIG_IOMMU_SUPPORT",
        "CONFIG_RPMSG",
        "CONFIG_REMOTEPROC",
        "CONFIG_DEVFREQ",
        "CONFIG_EXTCON",
        "CONFIG_SLIMBUS",
        "CONFIG_SOUNDWIRE",
        "CONFIG_GNSS",
        "CONFIG_INTERCONNECT",
        "CONFIG_FPGA",
        "CONFIG_NFC",
        "CONFIG_BT",
        "CONFIG_INFINIBAND",
        "CONFIG_STAGING",
        "CONFIG_DRM",
        "CONFIG_DRM_PANEL_ORIENTATION_QUIRKS",
        "CONFIG_KVM",
        "CONFIG_MACVLAN",
        "CONFIG_MACVTAP",
        "CONFIG_NET_9P",
        "CONFIG_9P_FS",
        "CONFIG_VXLAN",
        "CONFIG_GENEVE",
        "CONFIG_NET_IFE",
        "CONFIG_QRTR",
        "CONFIG_NVMEM_RMEM",
        "CONFIG_RESET_SIMPLE",
        "CONFIG_MTD_BLOCK2MTD",
        "CONFIG_MTD_SPI_NOR",
        "CONFIG_DM_CRYPT",
        "CONFIG_CRYPTO_USER_API_HASH",
        "CONFIG_SECURITY_APPARMOR",
        "CONFIG_SECURITY_SELINUX",
        "CONFIG_FTRACE",
        "CONFIG_PROFILING",
        "CONFIG_OPROFILE",
        "CONFIG_KPROBES",
        "CONFIG_KGDB",
        "CONFIG_MAGIC_SYSRQ",
    )
    # Match arm64 platform selection options from arch/arm64/Kconfig.platforms.
    known_platforms = {
        "CONFIG_ARCH_ACTIONS",
        "CONFIG_ARCH_SUNXI",
        "CONFIG_ARCH_ALPINE",
        "CONFIG_ARCH_APPLE",
        "CONFIG_ARCH_ARTPEC",
        "CONFIG_ARCH_AXIADO",
        "CONFIG_ARCH_BCM",
        "CONFIG_ARCH_BCM2835",
        "CONFIG_ARCH_BCM_IPROC",
        "CONFIG_ARCH_BCMBCA",
        "CONFIG_ARCH_BRCMSTB",
        "CONFIG_ARCH_BERLIN",
        "CONFIG_ARCH_BLAIZE",
        "CONFIG_ARCH_CIX",
        "CONFIG_ARCH_EXYNOS",
        "CONFIG_ARCH_K3",
        "CONFIG_ARCH_LG1K",
        "CONFIG_ARCH_HISI",
        "CONFIG_ARCH_KEEMBAY",
        "CONFIG_ARCH_MEDIATEK",
        "CONFIG_ARCH_MESON",
        "CONFIG_ARCH_MICROCHIP",
        "CONFIG_ARCH_SPARX5",
        "CONFIG_ARCH_MVEBU",
        "CONFIG_ARCH_NXP",
        "CONFIG_ARCH_LAYERSCAPE",
        "CONFIG_ARCH_MXC",
        "CONFIG_ARCH_S32",
        "CONFIG_ARCH_MA35",
        "CONFIG_ARCH_NPCM",
        "CONFIG_ARCH_QCOM",
        "CONFIG_ARCH_REALTEK",
        "CONFIG_ARCH_RENESAS",
        "CONFIG_ARCH_ROCKCHIP",
        "CONFIG_ARCH_SEATTLE",
        "CONFIG_ARCH_INTEL_SOCFPGA",
        "CONFIG_ARCH_SOPHGO",
        "CONFIG_ARCH_STM32",
        "CONFIG_ARCH_SYNQUACER",
        "CONFIG_ARCH_TEGRA",
        "CONFIG_ARCH_TESLA_FSD",
        "CONFIG_ARCH_SPRD",
        "CONFIG_ARCH_THUNDER",
        "CONFIG_ARCH_THUNDER2",
        "CONFIG_ARCH_UNIPHIER",
        "CONFIG_ARCH_VEXPRESS",
        "CONFIG_ARCH_VISCONTI",
        "CONFIG_ARCH_XGENE",
        "CONFIG_ARCH_ZYNQMP",
    }
    cfg = _parse_kconfig(config_path)
    disabled_set: set[str] = set()
    for sym, val in cfg.items():
        if val not in ("y", "m"):
            continue
        if sym in known_platforms and sym not in keep_arch:
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_NET_VENDOR_") and sym not in keep_net_vendor:
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_NET_DSA_") and sym not in keep_net_dsa:
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_SND_SOC_") and sym not in keep_snd_soc:
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_CRYPTO_DEV_"):
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_DRM_"):
            disabled_set.add(sym)
        elif sym.startswith("CONFIG_SENSORS_"):
            disabled_set.add(sym)
    for sym in explicit_disables:
        if cfg.get(sym) in ("y", "m"):
            disabled_set.add(sym)
    # Re-enable NF_TABLES_BRIDGE (needed for router-core/nftables) and any symbol
    # explicitly requested in base.config or feature fragments.
    disabled_set.discard("CONFIG_NF_TABLES_BRIDGE")
    if keep_symbols:
        disabled_set.difference_update(keep_symbols)
    return [f"# {sym} is not set" for sym in sorted(disabled_set)]


def configure_kernel(
    kernel_src: Path,
    repo_root: Path,
    *,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
    localversion: str = DEFAULT_LOCALVERSION,
    target: str | None = None,
) -> Path:
    """Generate and validate .config from defconfig + base.config + feature fragments."""
    repo_root = repo_root.resolve()
    kernel_src = kernel_src.resolve()
    env = _kernel_make_env()
    env["ARCH"] = arch
    env["CROSS_COMPILE"] = cross_compile

    _, base, config, _ = _target_inputs(repo_root, target)
    base_configs = [str(base / path) for path in config["kconfig"]]

    _run(
        ["make", f"ARCH={arch}", f"CROSS_COMPILE={cross_compile}", "defconfig"],
        cwd=kernel_src,
        env=env,
    )

    cfg_dir = repo_root / "build" / "kernel" / "kconfig"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    features_frag = cfg_dir / "features.config"
    features_frag.write_text(_collect_feature_kconfig_fragments(repo_root), encoding="utf-8")

    explicit_keep = {
        sym
        for frag in (*(Path(p) for p in base_configs), features_frag)
        for sym, val in _parse_kconfig(frag).items()
        if val in ("y", "m")
    }

    overrides_lines = [
        f'CONFIG_LOCALVERSION="{localversion}"',
        "# CONFIG_LOCALVERSION_AUTO is not set",
        "# CONFIG_CRYPTO_DEV_SAFEXCEL is not set",
        "CONFIG_DEBUG_INFO_NONE=y",
        "# CONFIG_DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT is not set",
        "# CONFIG_DEBUG_INFO_DWARF4 is not set",
        "# CONFIG_DEBUG_INFO_DWARF5 is not set",
        "# CONFIG_DEBUG_INFO_BTF is not set",
        "CONFIG_CC_OPTIMIZE_FOR_SIZE=y",
        "# CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE is not set",
        # Disable HSR so CONFIG_NET_DSA and CONFIG_NET_AIROHA stay built-in (=y).
        "# CONFIG_HSR is not set",
        # Linux 6.18 requires explicit ZRAM backend selection for zstd default comp.
        "CONFIG_ZRAM_BACKEND_ZSTD=y",
        "CONFIG_ZRAM_DEF_COMP_ZSTD=y",
        # Required by out-of-tree mt7915e debugfs fwlog relay channel.
        "CONFIG_RELAY=y",
        # Trim heavy server/desktop subsystems from arm64 defconfig.
        *_unused_defconfig_disables(kernel_src / ".config", keep_symbols=explicit_keep),
        "",
    ]
    overrides_frag = cfg_dir / "dros-overrides.config"
    overrides_frag.write_text("\n".join(overrides_lines), encoding="utf-8")

    merge_script = kernel_src / "scripts" / "kconfig" / "merge_config.sh"
    _run(
        [
            str(merge_script),
            "-m",
            "-O",
            str(kernel_src),
            str(kernel_src / ".config"),
            *base_configs,
            str(features_frag),
            str(overrides_frag),
        ],
        cwd=kernel_src,
        env=env,
    )
    _run(
        ["make", f"ARCH={arch}", f"CROSS_COMPILE={cross_compile}", "olddefconfig"],
        cwd=kernel_src,
        env=env,
    )
    _run(
        ["make", f"ARCH={arch}", f"CROSS_COMPILE={cross_compile}", "modules_prepare"],
        cwd=kernel_src,
        env=env,
    )

    config_path = kernel_src / ".config"
    _assert_kconfig_invariants(config_path)
    return config_path


def get_kernel_release(
    kernel_src: Path,
    *,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
) -> str:
    env = _kernel_make_env()
    res = _run(
        ["make", "-s", f"ARCH={arch}", f"CROSS_COMPILE={cross_compile}", "kernelrelease"],
        cwd=kernel_src,
        env=env,
        capture=True,
    )
    return res.stdout.strip()


def validate_dtb(dtb_path: Path) -> str:
    """Validate that a compiled DTB is readable via fdtget and return its root compatible."""
    if not dtb_path.is_file():
        raise FileNotFoundError(f"Expected DTB not found: {dtb_path}")
    fdtget = _find_tool("fdtget")
    res = _run([fdtget, str(dtb_path), "/", "compatible"], capture=True)
    compat = res.stdout.strip()
    if not compat:
        raise RuntimeError(f"DTB has empty root compatible string: {dtb_path}")
    return compat


def compile_kernel(
    kernel_src: Path,
    repo_root: Path,
    *,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
    jobs: int | None = None,
    dtbs: tuple[str, ...] | None = None,
) -> dict[str, Any]:
    """Compile Image, Image.gz, modules, and DTBs; verify gates and stage artifacts."""
    nproc = jobs or os.cpu_count() or 4
    env = _kernel_make_env()
    _run(
        [
            "make",
            f"ARCH={arch}",
            f"CROSS_COMPILE={cross_compile}",
            f"-j{nproc}",
            "Image",
            "Image.gz",
            "modules",
            "dtbs",
        ],
        cwd=kernel_src,
        env=env,
    )

    boot_dir = kernel_src / "arch" / arch / "boot"
    raw_image = boot_dir / "Image"
    gz_image = boot_dir / "Image.gz"
    if not raw_image.is_file() or not gz_image.is_file():
        raise RuntimeError(f"Kernel images missing under {boot_dir}")

    raw_size = raw_image.stat().st_size
    if raw_size > MAX_UNCOMPRESSED_KERNEL_BYTES:
        raise ValueError(
            f"Raw kernel Image size {raw_size} bytes ({raw_size / (1024 * 1024):.2f} MiB) "
            f"exceeds 36 MiB gate ({MAX_UNCOMPRESSED_KERNEL_BYTES} bytes)"
        )

    artifacts_dir = repo_root / "build" / "kernel" / "artifacts"
    artifacts_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(raw_image, artifacts_dir / "Image")
    shutil.copy2(gz_image, artifacts_dir / "Image.gz")

    dts_out_dir = boot_dir / "dts" / "airoha"
    dtb_info: dict[str, str] = {}
    for dtb_name in dtbs or _target_inputs(repo_root)[3]:
        dtb_src = dts_out_dir / dtb_name
        compat = validate_dtb(dtb_src)
        shutil.copy2(dtb_src, artifacts_dir / dtb_name)
        dtb_info[dtb_name] = compat

    krel = get_kernel_release(kernel_src, arch=arch, cross_compile=cross_compile)
    return {
        "kernel_release": krel,
        "image_bytes": raw_size,
        "image_gz_bytes": gz_image.stat().st_size,
        "artifacts_dir": artifacts_dir,
        "dtbs": dtb_info,
    }


def package_linux_image_deb(
    kernel_src: Path,
    repo_root: Path,
    out_dir: Path,
    *,
    kernel_version: str = DEFAULT_KERNEL_VERSION,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
) -> Path:
    """Package compiled kernel image, config, stripped modules, and DTBs as a Debian .deb."""
    krel = get_kernel_release(kernel_src, arch=arch, cross_compile=cross_compile)
    pkg_name = f"linux-image-{krel}"
    deb_version = f"{kernel_version}-1"
    pkgroot = repo_root / "build" / "kernel" / "pkg" / pkg_name
    if pkgroot.exists():
        shutil.rmtree(pkgroot)
    pkgroot.mkdir(parents=True, exist_ok=True)

    env = _kernel_make_env()
    _run(
        [
            "make",
            f"ARCH={arch}",
            f"CROSS_COMPILE={cross_compile}",
            f"INSTALL_MOD_PATH={pkgroot}",
            "INSTALL_MOD_STRIP=1",
            "modules_install",
        ],
        cwd=kernel_src,
        env=env,
    )

    mod_dir = pkgroot / "lib" / "modules" / krel
    for link_name in ("build", "source"):
        link_path = mod_dir / link_name
        if link_path.is_symlink() or link_path.exists():
            if link_path.is_dir() and not link_path.is_symlink():
                shutil.rmtree(link_path)
            else:
                link_path.unlink()

    depmod = _find_tool("depmod", "/usr/sbin/depmod")
    _run([depmod, "-b", str(pkgroot), krel])

    boot_dest = pkgroot / "boot"
    boot_dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(kernel_src / "arch" / arch / "boot" / "Image.gz", boot_dest / f"vmlinuz-{krel}")
    shutil.copy2(kernel_src / ".config", boot_dest / f"config-{krel}")

    dtb_dest = pkgroot / "usr" / "lib" / pkg_name / "airoha"
    dtb_dest.mkdir(parents=True, exist_ok=True)
    dts_out_dir = kernel_src / "arch" / arch / "boot" / "dts" / "airoha"
    for dtb_file in sorted(dts_out_dir.glob("an7581-*.dtb")):
        shutil.copy2(dtb_file, dtb_dest / dtb_file.name)

    _write_deb_control(
        pkgroot / "DEBIAN" / "control",
        {
            "Package": pkg_name,
            "Version": deb_version,
            "Architecture": arch,
            "Section": "kernel",
            "Priority": "optional",
            "Maintainer": "DROS <dev@dros.local>",
            "Provides": "linux-image-dros-an7581",
            "Description": f"Linux kernel {krel} for Airoha AN7581 (DROS)\n"
            " Built with CONFIG_DEBUG_INFO_NONE=y, CONFIG_CRYPTO_DEV_SAFEXCEL disabled,\n"
            " mainline ubiblock, SquashFS(XZ), UBIFS(ZSTD), OverlayFS, and AN7581 DTBs.",
        },
    )
    _write_exec_script(
        pkgroot / "DEBIAN" / "postinst",
        f"""#!/bin/sh
set -e
kver="{krel}"
if command -v depmod >/dev/null 2>&1; then
    depmod -a "$kver"
fi
if [ "${{INITRD:-}}" != "No" ] && command -v update-initramfs >/dev/null 2>&1; then
    update-initramfs -c -k "$kver" || update-initramfs -u -k "$kver"
fi
""",
    )

    out_deb = out_dir / f"{pkg_name}_{deb_version}_{arch}.deb"
    return _build_deb(pkgroot, out_deb)


def build_pon_modules_deb(
    kernel_src: Path,
    repo_root: Path,
    out_dir: Path,
    *,
    kernel_version: str = DEFAULT_KERNEL_VERSION,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
    jobs: int | None = None,
) -> dict[str, Any]:
    """Cross-compile internalized airoha-pon-modules and package .deb."""
    nproc = jobs or os.cpu_count() or 4
    krel = get_kernel_release(kernel_src, arch=arch, cross_compile=cross_compile)
    pkg_dir = repo_root / "packages" / "airoha-pon-modules"
    src_origin = pkg_dir / "src"
    if not src_origin.is_dir():
        raise FileNotFoundError(f"airoha-pon-modules source not found: {src_origin}")

    build_dir = repo_root / "build" / "kernel" / "oot" / "airoha-pon-modules"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_origin, build_dir, ignore=shutil.ignore_patterns(".git"))

    fe_src = build_dir / "airoha-pon-frontends" / "src"
    xpon_src = build_dir / "airoha-xpon" / "src"
    env = _kernel_make_env()

    # Step 1: frontends (exports Module.symvers required by airoha-xpon).
    _run(
        [
            "make",
            "-C",
            str(kernel_src),
            f"ARCH={arch}",
            f"CROSS_COMPILE={cross_compile}",
            f"M={fe_src}",
            f"-j{nproc}",
            "modules",
        ],
        env=env,
    )
    fe_symvers = fe_src / "Module.symvers"
    if not fe_symvers.is_file():
        raise RuntimeError(f"Frontend Module.symvers missing: {fe_symvers}")

    # Step 2: xPON MAC driver linked against frontend headers & symvers.
    _run(
        [
            "make",
            "-C",
            str(kernel_src),
            f"ARCH={arch}",
            f"CROSS_COMPILE={cross_compile}",
            f"M={xpon_src}",
            f"AIROHA_PON_FRONTEND_INCLUDE={fe_src}",
            f"KBUILD_EXTRA_SYMBOLS={fe_symvers}",
            f"-j{nproc}",
            "modules",
        ],
        env=env,
    )

    ko_files = sorted(fe_src.glob("*.ko")) + sorted(xpon_src.glob("*.ko"))
    if not ko_files:
        raise RuntimeError("No .ko modules produced from airoha-pon-modules")

    pkg_name = "airoha-pon-modules"
    deb_version = f"{kernel_version}-1"
    pkgroot = repo_root / "build" / "kernel" / "pkg" / pkg_name
    if pkgroot.exists():
        shutil.rmtree(pkgroot)
    extra_dir = pkgroot / "lib" / "modules" / krel / "extra"
    extra_dir.mkdir(parents=True, exist_ok=True)

    modinfo = _find_tool("modinfo", "/usr/sbin/modinfo")
    mod_summaries: dict[str, str] = {}
    for ko in ko_files:
        dest = extra_dir / ko.name
        shutil.copy2(ko, dest)
        _strip_kernel_module(dest, cross_compile)
        mod_summaries[ko.name] = _run([modinfo, str(dest)], capture=True).stdout.strip()

    # Package EN7572 optical frontend firmware alongside the module.
    fe_fw_src = pkg_dir / "firmware" / "airoha" / "en7572"
    if fe_fw_src.is_dir():
        fe_fw_dest = pkgroot / "lib" / "firmware" / "airoha" / "en7572"
        fe_fw_dest.mkdir(parents=True, exist_ok=True)
        for fw_name in ("A60993.elf.pm", "A60993.elf.dm"):
            src_fw = fe_fw_src / fw_name
            if src_fw.is_file():
                shutil.copy2(src_fw, fe_fw_dest / fw_name)

    modules_load_src = pkg_dir / "etc" / "modules-load.d" / "airoha-pon.conf"
    modules_load_dest = pkgroot / "etc" / "modules-load.d" / "airoha-pon.conf"
    modules_load_dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(modules_load_src, modules_load_dest)

    (pkgroot / "DEBIAN").mkdir(parents=True, exist_ok=True)
    (pkgroot / "DEBIAN" / "conffiles").write_text(
        "/etc/modules-load.d/airoha-pon.conf\n", encoding="utf-8"
    )
    _write_deb_control(
        pkgroot / "DEBIAN" / "control",
        {
            "Package": pkg_name,
            "Version": deb_version,
            "Architecture": arch,
            "Section": "kernel",
            "Priority": "optional",
            "Maintainer": "DROS <dev@dros.local>",
            "Depends": f"linux-image-{krel}",
            "Description": "Airoha AN7581 xPON MAC and optical frontend kernel modules\n"
            " Built from internalized GPL-2.0 source in packages/airoha-pon-modules/.",
        },
    )
    _write_exec_script(
        pkgroot / "DEBIAN" / "postinst",
        f"""#!/bin/sh
set -e
if command -v depmod >/dev/null 2>&1; then
    depmod -a "{krel}"
fi
""",
    )
    _write_exec_script(
        pkgroot / "DEBIAN" / "postrm",
        f"""#!/bin/sh
set -e
if command -v depmod >/dev/null 2>&1; then
    depmod -a "{krel}"
fi
""",
    )

    out_deb = out_dir / f"{pkg_name}_{deb_version}_{arch}.deb"
    _build_deb(pkgroot, out_deb)
    return {"deb": out_deb, "modules": sorted(mod_summaries.keys()), "modinfo": mod_summaries}


def _prepare_mt76_backport_shim(shim_root: Path) -> Path:
    bp_dir = shim_root / "backport"
    bp_dir.mkdir(parents=True, exist_ok=True)
    (bp_dir / "autoconf.h").write_text(
        "/* Minimal backport autoconf shim for standalone openwrt/mt76 Kbuild. */\n"
        "#ifndef _DROS_BACKPORT_AUTOCONF_H\n"
        "#define _DROS_BACKPORT_AUTOCONF_H\n"
        "#include <generated/autoconf.h>\n"
        "#endif\n",
        encoding="utf-8",
    )
    return shim_root


def build_mt76_modules_deb(
    kernel_src: Path,
    repo_root: Path,
    out_dir: Path,
    *,
    kernel_version: str = DEFAULT_KERNEL_VERSION,
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
    jobs: int | None = None,
) -> dict[str, Any]:
    """Cross-compile openwrt/mt76 + DROS AN7581 NPU WED patch queue and verify module params."""
    nproc = jobs or os.cpu_count() or 4
    krel = get_kernel_release(kernel_src, arch=arch, cross_compile=cross_compile)
    src_origin = repo_root / "build" / "sources" / "airoha-mt76"
    if not src_origin.is_dir():
        raise FileNotFoundError(f"airoha-mt76 source not found: {src_origin}")

    build_dir = repo_root / "build" / "kernel" / "oot" / "airoha-mt76"
    if build_dir.exists():
        shutil.rmtree(build_dir)
    build_dir.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_origin, build_dir, ignore=shutil.ignore_patterns(".git"))

    mt76_patches_dir = repo_root / "packages" / "airoha-mt76-modules" / "patches"
    if mt76_patches_dir.is_dir():
        for patch_file in sorted(mt76_patches_dir.glob("*.patch")):
            _apply_patch_file(build_dir, patch_file)

    shim_dir = _prepare_mt76_backport_shim(repo_root / "build" / "kernel" / "oot" / "mt76-shim")
    # Pass KCPPFLAGS (not NOSTDINC_FLAGS) so Kbuild preserves -nostdinc and GCC system headers.
    kcppflags = shlex.join(["-DCONFIG_MT76_LEDS", "-DCONFIG_MT76_NPU", "-DCONFIG_MT7915_NPU"])
    kcppflags += f" -I{shim_dir}"

    kbuild_vars = [
        "CONFIG_MT76_CORE=m",
        "CONFIG_MT76_LEDS=y",
        "CONFIG_MT76_CONNAC_LIB=m",
        "CONFIG_MT7915E=m",
        "CONFIG_MT76_NPU=y",
        "CONFIG_MT7915_NPU=y",
        # Explicitly disable unrelated bus/chip drivers to avoid pulling unused backport APIs.
        "CONFIG_MT76_USB=n",
        "CONFIG_MT76_SDIO=n",
        "CONFIG_MT76x02_LIB=n",
        "CONFIG_MT76x02_USB=n",
        "CONFIG_MT76x0_COMMON=n",
        "CONFIG_MT76x0E=n",
        "CONFIG_MT76x0U=n",
        "CONFIG_MT76x2_COMMON=n",
        "CONFIG_MT76x2E=n",
        "CONFIG_MT76x2U=n",
        "CONFIG_MT7603E=n",
        "CONFIG_MT7615_COMMON=n",
        "CONFIG_MT7615E=n",
        "CONFIG_MT792x_LIB=n",
        "CONFIG_MT792x_USB=n",
        "CONFIG_MT7921_COMMON=n",
        "CONFIG_MT7921E=n",
        "CONFIG_MT7921S=n",
        "CONFIG_MT7921U=n",
        "CONFIG_MT7925_COMMON=n",
        "CONFIG_MT7925E=n",
        "CONFIG_MT7925U=n",
        "CONFIG_MT7996E=n",
        "CONFIG_MT798X_WMAC=n",
        "CONFIG_NL80211_TESTMODE=y",
    ]
    env = _kernel_make_env()
    _run(
        [
            "make",
            "-C",
            str(kernel_src),
            f"ARCH={arch}",
            f"CROSS_COMPILE={cross_compile}",
            f"M={build_dir}",
            f"KCPPFLAGS={kcppflags}",
            f"-j{nproc}",
            *kbuild_vars,
            "modules",
        ],
        env=env,
    )

    expected_kos = (
        build_dir / "mt76.ko",
        build_dir / "mt76-connac-lib.ko",
        build_dir / "mt7915" / "mt7915e.ko",
    )
    for ko in expected_kos:
        if not ko.is_file():
            raise RuntimeError(f"Expected mt76 module not built: {ko}")

    pkg_name = "airoha-mt76-modules"
    deb_version = f"{kernel_version}-1"
    pkgroot = repo_root / "build" / "kernel" / "pkg" / pkg_name
    if pkgroot.exists():
        shutil.rmtree(pkgroot)
    updates_dir = pkgroot / "lib" / "modules" / krel / "updates" / "airoha-mt76"
    updates_dir.mkdir(parents=True, exist_ok=True)

    modinfo = _find_tool("modinfo", "/usr/sbin/modinfo")
    readelf = _find_tool(f"{cross_compile}readelf")
    mod_summaries: dict[str, str] = {}
    for ko in expected_kos:
        dest = updates_dir / ko.name
        shutil.copy2(ko, dest)
        _strip_kernel_module(dest, cross_compile)
        mod_summaries[ko.name] = _run([modinfo, str(dest)], capture=True).stdout.strip()

    mt7915e_dest = updates_dir / "mt7915e.ko"
    elf_hdr = _run([readelf, "-h", str(mt7915e_dest)], capture=True).stdout
    if "AArch64" not in elf_hdr:
        raise RuntimeError(f"mt7915e.ko is not an AArch64 ELF:\n{elf_hdr}")

    mt7915e_info = mod_summaries["mt7915e.ko"]
    for parm in ("wed_enable", "npu_enable"):
        if not re.search(rf"^parm:\s+{re.escape(parm)}:", mt7915e_info, re.MULTILINE):
            raise RuntimeError(
                f"mt7915e.ko missing required parameter '{parm}'; modinfo:\n{mt7915e_info}"
            )

    _write_deb_control(
        pkgroot / "DEBIAN" / "control",
        {
            "Package": pkg_name,
            "Version": deb_version,
            "Architecture": arch,
            "Section": "kernel",
            "Priority": "optional",
            "Maintainer": "DROS <dev@dros.local>",
            "Depends": f"linux-image-{krel}",
            "Description": "Out-of-tree openwrt/mt76 + DROS AN7581 NPU WED patch queue\n"
            " Installed into updates/airoha-mt76/ to override mainline mt7915e.",
        },
    )
    _write_exec_script(
        pkgroot / "DEBIAN" / "postinst",
        f"""#!/bin/sh
set -e
if command -v depmod >/dev/null 2>&1; then
    depmod -a "{krel}"
fi
""",
    )
    _write_exec_script(
        pkgroot / "DEBIAN" / "postrm",
        f"""#!/bin/sh
set -e
if command -v depmod >/dev/null 2>&1; then
    depmod -a "{krel}"
fi
""",
    )

    out_deb = out_dir / f"{pkg_name}_{deb_version}_{arch}.deb"
    _build_deb(pkgroot, out_deb)
    return {"deb": out_deb, "modules": sorted(mod_summaries.keys()), "modinfo": mod_summaries}


def build_npu_firmware_debs(repo_root: Path, out_dir: Path) -> dict[str, Any]:
    """Build mutually exclusive wired and MT7916-hardened Airoha NPU firmware .debs."""
    results: dict[str, Any] = {}

    # 1. Wired EN7581 NPU firmware from linux-firmware.
    lf_dir = repo_root / "build" / "sources" / "linux-firmware" / "airoha"
    wired_data = lf_dir / "en7581_npu_data.bin"
    wired_rv32 = lf_dir / "en7581_npu_rv32.bin"
    for fpath in (wired_data, wired_rv32):
        if not fpath.is_file():
            raise FileNotFoundError(f"Missing wired NPU firmware blob: {fpath}")

    wired_pkg = "airoha-en7581-npu-firmware"
    wired_root = repo_root / "build" / "kernel" / "pkg" / wired_pkg
    if wired_root.exists():
        shutil.rmtree(wired_root)
    wired_fw_dir = wired_root / "lib" / "firmware" / "airoha"
    wired_fw_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(wired_data, wired_fw_dir / "en7581_npu_data.bin")
    shutil.copy2(wired_rv32, wired_fw_dir / "en7581_npu_rv32.bin")

    _write_deb_control(
        wired_root / "DEBIAN" / "control",
        {
            "Package": wired_pkg,
            "Version": WIRED_NPU_FW_VERSION,
            "Architecture": "all",
            "Section": "non-free-firmware",
            "Priority": "optional",
            "Maintainer": "DROS <dev@dros.local>",
            "Provides": "airoha-npu-firmware",
            "Conflicts": "airoha-npu-firmware",
            "Replaces": "airoha-npu-firmware",
            "Description": "Airoha EN7581 wired NPU firmware from linux-firmware",
        },
    )
    wired_deb = _build_deb(wired_root, out_dir / f"{wired_pkg}_{WIRED_NPU_FW_VERSION}_all.deb")
    results[wired_pkg] = {
        "deb": wired_deb,
        "rv32_sha256": _sha256(wired_rv32),
        "data_sha256": _sha256(wired_data),
    }

    # 2. MT7916 Wi-Fi offload NPU firmware with all 3 internalized RV32 TDMA hardening passes.
    mt_pkg_dir = repo_root / "packages" / "airoha-npu-firmware"
    mt_manifest = yaml.safe_load((mt_pkg_dir / "package.yaml").read_text(encoding="utf-8"))
    mt_variant = next(
        (
            v
            for v in mt_manifest.get("variants", [])
            if isinstance(v, dict) and v.get("name") == "airoha-en7581-mt7916-npu-firmware"
        ),
        None,
    )
    if mt_variant is None:
        raise ValueError(
            "packages/airoha-npu-firmware/package.yaml missing variant "
            "'airoha-en7581-mt7916-npu-firmware'"
        )
    expected_hashes: dict[str, str] = {}
    for entry in mt_variant.get("files", []):
        if isinstance(entry, dict) and entry.get("src") and entry.get("sha256"):
            expected_hashes[Path(str(entry["src"])).name] = str(entry["sha256"]).lower()

    fw_files_dir = mt_pkg_dir / "blobs"
    stock_data = fw_files_dir / "en7581_MT7916_npu_data.bin"
    stock_rv32 = fw_files_dir / "en7581_MT7916_npu_rv32.bin"
    tools_dir = mt_pkg_dir / str(mt_variant.get("hardening_tools_dir", "tools"))
    passes = (
        tools_dir / "tdma_length_guard.py",
        tools_dir / "pipeline_order.py",
        tools_dir / "tdma_enqueue_lock.py",
    )
    for fpath in (stock_data, stock_rv32, *passes):
        if not fpath.is_file():
            raise FileNotFoundError(f"Missing MT7916 NPU firmware input: {fpath}")

    for blob in (stock_data, stock_rv32):
        expected = expected_hashes.get(blob.name)
        if not expected:
            raise ValueError(
                f"packages/airoha-npu-firmware/package.yaml missing sha256 for {blob.name}"
            )
        actual = _sha256(blob)
        if actual != expected:
            raise ValueError(
                f"SHA-256 mismatch for {blob}: expected {expected}, got {actual}"
            )

    mt_pkg = "airoha-en7581-mt7916-npu-firmware"
    mt_stage = repo_root / "build" / "kernel" / "oot" / mt_pkg
    if mt_stage.exists():
        shutil.rmtree(mt_stage)
    mt_stage.mkdir(parents=True, exist_ok=True)
    hardened_rv32 = mt_stage / "en7581_MT7916_npu_rv32.bin"

    _run([sys.executable, str(passes[0]), str(stock_rv32), str(hardened_rv32)])
    _run([sys.executable, str(passes[1]), str(hardened_rv32), str(hardened_rv32)])
    _run([sys.executable, str(passes[2]), str(hardened_rv32), str(hardened_rv32)])

    stock_hash = _sha256(stock_rv32)
    hardened_hash = _sha256(hardened_rv32)
    if stock_hash == hardened_hash:
        raise RuntimeError(
            "MT7916 NPU RV32 hardening passes produced identical binary to stock input"
        )

    mt_root = repo_root / "build" / "kernel" / "pkg" / mt_pkg
    if mt_root.exists():
        shutil.rmtree(mt_root)
    mt_fw_dir = mt_root / "lib" / "firmware" / "airoha"
    mt_fw_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(stock_data, mt_fw_dir / "en7581_MT7916_npu_data.bin")
    shutil.copy2(hardened_rv32, mt_fw_dir / "en7581_MT7916_npu_rv32.bin")

    _write_deb_control(
        mt_root / "DEBIAN" / "control",
        {
            "Package": mt_pkg,
            "Version": MT7916_NPU_FW_VERSION,
            "Architecture": "all",
            "Section": "non-free-firmware",
            "Priority": "optional",
            "Maintainer": "DROS <dev@dros.local>",
            "Provides": "airoha-npu-firmware",
            "Conflicts": "airoha-npu-firmware",
            "Replaces": "airoha-npu-firmware",
            "Description": "Airoha EN7581 MT7916 NPU RV32 firmware (TDMA hardened)\n"
            " Processed by tdma_length_guard, pipeline_order, and tdma_enqueue_lock.",
        },
    )
    mt_deb = _build_deb(mt_root, out_dir / f"{mt_pkg}_{MT7916_NPU_FW_VERSION}_all.deb")
    results[mt_pkg] = {
        "deb": mt_deb,
        "stock_rv32_sha256": stock_hash,
        "hardened_rv32_sha256": hardened_hash,
        "data_sha256": _sha256(stock_data),
    }

    return results


def build_all_kernel_artifacts(
    repo_root: Path,
    *,
    kernel_version: str | None = None,
    kernel_stream: str = "6.18",
    arch: str = DEFAULT_ARCH,
    cross_compile: str = DEFAULT_CROSS_COMPILE,
    jobs: int | None = None,
    force: bool = False,
    target: str | None = None,
) -> dict[str, Any]:
    """Run full kernel, DTBs, out-of-tree modules, and NPU firmware build pipeline."""
    repo_root = repo_root.resolve()
    effective_version = kernel_version or resolve_locked_kernel_version(repo_root, kernel_stream)
    debs_out = repo_root / "build" / "debs" / "kernel"
    debs_out.mkdir(parents=True, exist_ok=True)
    for stale in debs_out.glob("*.deb"):
        stale.unlink()

    kernel_src = prepare_kernel_source(
        repo_root,
        kernel_version=effective_version,
        kernel_stream=kernel_stream,
        force=force,
        target=target,
    )
    configure_kernel(
        kernel_src, repo_root, arch=arch, cross_compile=cross_compile, target=target
    )
    compile_info = compile_kernel(
        kernel_src,
        repo_root,
        dtbs=_target_inputs(repo_root, target)[3],
        arch=arch,
        cross_compile=cross_compile,
        jobs=jobs,
    )
    linux_deb = package_linux_image_deb(
        kernel_src,
        repo_root,
        debs_out,
        kernel_version=effective_version,
        arch=arch,
        cross_compile=cross_compile,
    )
    pon_info = build_pon_modules_deb(
        kernel_src,
        repo_root,
        debs_out,
        kernel_version=effective_version,
        arch=arch,
        cross_compile=cross_compile,
        jobs=jobs,
    )
    mt76_info = build_mt76_modules_deb(
        kernel_src,
        repo_root,
        debs_out,
        kernel_version=effective_version,
        arch=arch,
        cross_compile=cross_compile,
        jobs=jobs,
    )
    npu_fw_info = build_npu_firmware_debs(repo_root, debs_out)

    return {
        "kernel": compile_info,
        "linux_image_deb": linux_deb,
        "pon_modules": pon_info,
        "mt76_modules": mt76_info,
        "npu_firmware": npu_fw_info,
    }
