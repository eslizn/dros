"""U-Boot FIT (.its) generator, external-data packer, and dual memory-window gate checker."""

from __future__ import annotations

import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

from dros_build.models import ResolvedBoard

MIB = 1024 * 1024
UBOOT_WINDOW_LIMIT_MIB = 64
FIT_ALIGN_BYTES = 4096


@dataclass(frozen=True)
class FitPackResult:
    output_path: Path
    fit_bytes: int
    raw_kernel_bytes: int
    rootfs_offset: int
    rootfs_size: int
    components: dict[str, int]
    its_path: Path


def verify_image_gates(
    fit_bytes: int,
    uncompressed_kernel_bytes: int,
    *,
    max_fit_mib: int = 58,
    max_kernel_mib: int = 36,
) -> None:
    """Enforce both U-Boot flash verification and kernel decompression memory gates."""
    if max_fit_mib >= UBOOT_WINDOW_LIMIT_MIB:
        raise ValueError(
            f"max_fit_mib ({max_fit_mib}) must be strictly below {UBOOT_WINDOW_LIMIT_MIB} MiB"
        )
    max_fit_bytes = max_fit_mib * MIB
    if fit_bytes <= 0:
        raise ValueError(f"FIT image size must be positive, got {fit_bytes}")
    if fit_bytes > max_fit_bytes:
        raise ValueError(
            f"FIT image size {fit_bytes} bytes ({fit_bytes / MIB:.2f} MiB) exceeds "
            f"{max_fit_mib} MiB gate (uboot-an758x $loadaddr/$verifyaddr span is 64 MiB)"
        )

    max_kernel_bytes = max_kernel_mib * MIB
    if uncompressed_kernel_bytes <= 0:
        raise ValueError(
            f"Uncompressed kernel size must be positive, got {uncompressed_kernel_bytes}"
        )
    if uncompressed_kernel_bytes > max_kernel_bytes:
        raise ValueError(
            f"Uncompressed kernel size {uncompressed_kernel_bytes} bytes "
            f"({uncompressed_kernel_bytes / MIB:.2f} MiB) exceeds {max_kernel_mib} MiB "
            "decompression safety gate"
        )


def render_its(
    board: ResolvedBoard,
    *,
    kernel_path: str = "Image.gz",
    dtb_path: str | None = None,
    initramfs_path: str = "initramfs.cpio.xz",
    rootfs_path: str = "rootfs.squashfs",
    compatible: str | None = None,
) -> str:
    """Render an external-data FIT source (.its) compatible with uboot-an758x and ubiblock."""
    resolved_dtb = dtb_path or board.dtb
    loadaddr = board.kernel_loadaddr
    board_compat = compatible or board.id.replace("_", ",", 1)
    return f"""/dts-v1/;

/ {{
\tdescription = "DROS FIT image for {board.vendor} {board.model} ({board.variant})";
\t#address-cells = <1>;

\timages {{
\t\tkernel-1 {{
\t\t\tdescription = "Linux Kernel ({board.arch})";
\t\t\tdata = /incbin/("{kernel_path}");
\t\t\ttype = "kernel";
\t\t\tarch = "{board.arch}";
\t\t\tos = "linux";
\t\t\tcompression = "gzip";
\t\t\tload = <{loadaddr}>;
\t\t\tentry = <{loadaddr}>;
\t\t\thash-1 {{
\t\t\t\talgo = "crc32";
\t\t\t}};
\t\t\thash-2 {{
\t\t\t\talgo = "sha256";
\t\t\t}};
\t\t}};

\t\tfdt-1 {{
\t\t\tdescription = "Flattened Device Tree ({resolved_dtb})";
\t\t\tdata = /incbin/("{resolved_dtb}");
\t\t\ttype = "flat_dt";
\t\t\tarch = "{board.arch}";
\t\t\tcompression = "none";
\t\t\thash-1 {{
\t\t\t\talgo = "crc32";
\t\t\t}};
\t\t\thash-2 {{
\t\t\t\talgo = "sha256";
\t\t\t}};
\t\t}};

\t\tramdisk-1 {{
\t\t\tdescription = "Debian initramfs (ubiblock + UBIFS zstd overlay)";
\t\t\tdata = /incbin/("{initramfs_path}");
\t\t\ttype = "ramdisk";
\t\t\tarch = "{board.arch}";
\t\t\tos = "linux";
\t\t\tcompression = "none";
\t\t\thash-1 {{
\t\t\t\talgo = "crc32";
\t\t\t}};
\t\t\thash-2 {{
\t\t\t\talgo = "sha256";
\t\t\t}};
\t\t}};

\t\trootfs {{
\t\t\tdescription = "Read-only SquashFS root filesystem (XZ ARM BCJ)";
\t\t\tdata = /incbin/("{rootfs_path}");
\t\t\ttype = "filesystem";
\t\t\tarch = "{board.arch}";
\t\t\tcompression = "none";
\t\t\thash-1 {{
\t\t\t\talgo = "crc32";
\t\t\t}};
\t\t\thash-2 {{
\t\t\t\talgo = "sha256";
\t\t\t}};
\t\t}};
\t}};

\tconfigurations {{
\t\tdefault = "config-1";

\t\tconfig-1 {{
\t\t\tdescription = "DROS ({board.id})";
\t\t\tcompatible = "{board_compat}";
\t\t\tkernel = "kernel-1";
\t\t\tfdt = "fdt-1";
\t\t\tramdisk = "ramdisk-1";
\t\t\tloadables = "rootfs";
\t\t}};
\t}};
}};
"""


def _pad_file_to_alignment(path: Path, align: int = FIT_ALIGN_BYTES) -> int:
    size = path.stat().st_size
    remainder = size % align
    if remainder:
        pad = align - remainder
        with path.open("ab") as fh:
            fh.write(b"\x00" * pad)
        return size + pad
    return size


def _read_fdt_uint(itb_path: Path, node: str, prop: str) -> int:
    result = subprocess.run(
        ["fdtget", "-t", "u", str(itb_path), node, prop],
        check=True,
        capture_output=True,
        text=True,
    )
    return int(result.stdout.strip())


def _detect_dtb_primary_compatible(dtb_path: Path) -> str | None:
    res = subprocess.run(
        ["fdtget", str(dtb_path), "/", "compatible"],
        check=False,
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        return None
    tokens = res.stdout.strip().split()
    return tokens[0] if tokens else None


def pack_fit_image(
    board: ResolvedBoard,
    *,
    kernel_gz_path: Path,
    raw_kernel_path: Path,
    dtb_path: Path,
    initramfs_path: Path,
    rootfs_squashfs_path: Path,
    output_itb: Path,
    stage_dir: Path | None = None,
    max_fit_mib: int | None = None,
    max_kernel_mib: int | None = None,
    compatible: str | None = None,
) -> FitPackResult:
    """Pack an external-static FIT (.itb) image and enforce dual memory-window gates."""
    for label, path in (
        ("kernel_gz", kernel_gz_path),
        ("raw_kernel", raw_kernel_path),
        ("dtb", dtb_path),
        ("initramfs", initramfs_path),
        ("rootfs_squashfs", rootfs_squashfs_path),
    ):
        if not path.is_file():
            raise FileNotFoundError(f"FIT input missing ({label}): {path}")

    resolved_out = output_itb.resolve()
    work_dir = (stage_dir or (resolved_out.parent / f".fit-stage-{board.id}")).resolve()
    if work_dir.exists():
        shutil.rmtree(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)
    resolved_out.parent.mkdir(parents=True, exist_ok=True)

    staged_kernel = work_dir / "Image.gz"
    staged_dtb = work_dir / board.dtb
    staged_initramfs = work_dir / "initramfs.cpio.xz"
    staged_rootfs = work_dir / "rootfs.squashfs"

    shutil.copy2(kernel_gz_path, staged_kernel)
    shutil.copy2(dtb_path, staged_dtb)
    shutil.copy2(initramfs_path, staged_initramfs)
    shutil.copy2(rootfs_squashfs_path, staged_rootfs)
    rootfs_padded_size = _pad_file_to_alignment(staged_rootfs, FIT_ALIGN_BYTES)

    resolved_compat = compatible or _detect_dtb_primary_compatible(staged_dtb)
    its_path = work_dir / "board.its"
    its_text = render_its(
        board,
        kernel_path=staged_kernel.name,
        dtb_path=staged_dtb.name,
        initramfs_path=staged_initramfs.name,
        rootfs_path=staged_rootfs.name,
        compatible=resolved_compat,
    )
    its_path.write_text(its_text, encoding="utf-8")

    subprocess.run(
        [
            "mkimage",
            "-E",
            "-B",
            hex(FIT_ALIGN_BYTES),
            "-p",
            hex(FIT_ALIGN_BYTES),
            "-f",
            its_path.name,
            str(resolved_out),
        ],
        cwd=work_dir,
        check=True,
    )

    rootfs_offset = _read_fdt_uint(resolved_out, "/images/rootfs", "data-position")
    rootfs_size = _read_fdt_uint(resolved_out, "/images/rootfs", "data-size")
    if rootfs_offset <= 0 or rootfs_offset % FIT_ALIGN_BYTES != 0:
        raise ValueError(
            f"FIT /images/rootfs data-position {rootfs_offset} is not "
            f"{FIT_ALIGN_BYTES}-byte aligned"
        )
    if rootfs_size <= 0 or rootfs_size % FIT_ALIGN_BYTES != 0:
        raise ValueError(
            f"FIT /images/rootfs data-size {rootfs_size} is not {FIT_ALIGN_BYTES}-byte aligned"
        )
    loadables_res = subprocess.run(
        ["fdtget", str(resolved_out), "/configurations/config-1", "loadables"],
        check=True,
        capture_output=True,
        text=True,
    )
    if "rootfs" not in loadables_res.stdout.strip().split():
        raise ValueError(
            "FIT /configurations/config-1 loadables must include 'rootfs' for uboot-an758x"
        )

    fit_bytes = resolved_out.stat().st_size
    raw_kernel_bytes = raw_kernel_path.stat().st_size
    verify_image_gates(
        fit_bytes,
        raw_kernel_bytes,
        max_fit_mib=board.max_fit_size_mib if max_fit_mib is None else max_fit_mib,
        max_kernel_mib=(
            board.max_uncompressed_kernel_mib if max_kernel_mib is None else max_kernel_mib
        ),
    )

    components = {
        "kernel_gz": staged_kernel.stat().st_size,
        "raw_kernel": raw_kernel_bytes,
        "dtb": staged_dtb.stat().st_size,
        "initramfs": staged_initramfs.stat().st_size,
        "rootfs_squashfs": rootfs_padded_size,
    }
    return FitPackResult(
        output_path=resolved_out,
        fit_bytes=fit_bytes,
        raw_kernel_bytes=raw_kernel_bytes,
        rootfs_offset=rootfs_offset,
        rootfs_size=rootfs_size,
        components=components,
        its_path=its_path,
    )
