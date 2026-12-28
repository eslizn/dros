"""U-Boot FIT (.its) generator and dual memory-window size gate checker."""

from __future__ import annotations

from bifrost_build.models import ResolvedBoard

MIB = 1024 * 1024
UBOOT_WINDOW_LIMIT_MIB = 64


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
    board_compat = compatible or board.id.replace("_", ",")
    return f"""/dts-v1/;

/ {{
\tdescription = "Bifrost OS FIT image for {board.vendor} {board.model} ({board.variant})";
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
\t\t\t\talgo = "sha1";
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
\t\t\t\talgo = "sha1";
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
\t\t\t\talgo = "sha1";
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
\t\t\t\talgo = "sha1";
\t\t\t}};
\t\t}};
\t}};

\tconfigurations {{
\t\tdefault = "config-1";

\t\tconfig-1 {{
\t\t\tdescription = "Bifrost OS ({board.id})";
\t\t\tcompatible = "{board_compat}";
\t\t\tkernel = "kernel-1";
\t\t\tfdt = "fdt-1";
\t\t\tramdisk = "ramdisk-1";
\t\t}};
\t}};
}};
"""
