# 02. Storage Layout, Memory Gates & Lossless Trimming

> **Language / 语言**：[简体中文](../02-storage-and-trimming.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. 256 MiB Parallel NAND & UBI Volume Contract

All three Phase 1 boards (`HG5382A`, `HG5585F-CT`, `HG5585F-CU`) use **256 MiB 8-bit Parallel NAND** (`128 KiB` PEB, `2048 B` page). DROS follows the exact partition and UBI volume layout of `pbs05/uboot-an758x`:

```text
256 MiB Parallel NAND (nand0)
├── mtd0: bl2 (128 KiB, 0x00000000 - 0x00020000)   --> BL1 header (0x800) + TF-A BL2 preloader [DO NOT OVERWRITE]
└── mtd1: ubi (~255.8 MiB, 0x00020000 - End)       --> Minus trailing NAND BMT/bad-block reserve
    ├── [vol: fip]         (static, 1 MiB)         --> TF-A BL31 + uboot-an758x (with Web Recovery) [DO NOT OVERWRITE]
    ├── [vol: ubootenv]    (dynamic, ~124 KiB)     --> Primary U-Boot environment [DO NOT OVERWRITE]
    ├── [vol: ubootenv2]   (dynamic, ~124 KiB)     --> Redundant U-Boot environment [DO NOT OVERWRITE]
    ├── [vol: factory]     (dynamic, 1 MiB)        --> BOSA optical cal / MT7916 EEPROM / MAC / PON SN [DO NOT OVERWRITE]
    ├── [vol: fit]         (dynamic, ~49-55 MiB)   --> Single DROS FIT (.itb): Image.gz + DTB + initrd + SquashFS (max 58 MiB)
    ├── [vol: rootfs_data] (dynamic, ~118 MiB)     --> Writable UBIFS (compr=zstd) overlay
    └── [unallocated LEBs] (~64 MiB reserved)      --> Staging space for live atomic fit-sysupgrade (fit.new)
```

> **Note**: `uboot-an758x` Web Recovery deletes `rootfs_data` (**wiping user data**) before staging `fit.new` and renaming it to `fit`; in-OS `fit-sysupgrade` preserves `rootfs_data` by staging `fit.new` in the `64 MiB` unallocated reserve and running `ubirename /dev/ubi0 fit fit.old fit.new fit`. Neither touches `bl2`, `fip`, `ubootenv*`, or `factory`. On first boot over an empty full-disk `rootfs_data` created by U-Boot, DROS's `initramfs` automatically shrinks and recreates it to keep the `64 MiB` reserve.

---

## 2. Physical Memory Map & Dual Hard Gates

From `an7581.dtsi` and `uboot-an758x`'s `include/env/airoha/an758x-ubi.env`, the 512 MiB DDR4 layout and boot windows on AN7581 are:

```text
0x80000000 ┌──────────────────────────────┐
           │ atf@80000000 (2 MiB, no-map) │  TF-A BL31
0x84000000 ├──────────────────────────────┤
           │ npu_binary (10 MiB, no-map)  │  NPU RV32 firmware and data
0x87000000 ├──────────────────────────────┤
           │ qdma0_buf (32 MiB, no-map)   │  QDMA0 hardware queue buffer
0x89000000 ├──────────────────────────────┤
           │ qdma1_buf (16 MiB, no-map)   │  QDMA1 hardware queue buffer
0x8a000000 ├──────────────────────────────┤  <-- HG5585F KERNEL_LOADADDR (96 MiB to $loadaddr)
0x8c000000 ├──────────────────────────────┤  <-- HG5382A KERNEL_LOADADDR (64 MiB to $loadaddr)
           │  [Kernel decompress window]  │      Hard gate: raw Image <= 36 MiB
0x90000000 ├──────────────────────────────┤  <-- U-Boot $loadaddr (FIT read/upload base)
           │  [FIT .itb buffer window]    │      Hard gate: full .itb <= 58 MiB
0x94000000 ├──────────────────────────────┤  <-- U-Boot $verifyaddr (cmp.b verify buffer)
           │  [U-Boot verify buffer]      │
0xa0000000 └──────────────────────────────┘  End of 512 MiB RAM (~415 MiB usable by Linux)
```

### Dual CI Hard Gates
`verify_image_gates()` in `tools/dros_build/fit_image.py` enforces on every build:
1. **FIT `.itb` total size `<= 58 MiB` (`60,817,408` B)**: `$verifyaddr - $loadaddr` = `0x04000000` (`64 MiB`). Exceeding 64 MiB overwrites the verify region during flashing; capping at `58 MiB` keeps a `6 MiB` safety buffer.
2. **Uncompressed raw `Image` `<= 36 MiB` (`37,748,736` B)**: Prevents `HG5382A` decompression (plus BSS) at `0x8c000000` from colliding with `ramdisk`/`fdt` data at `0x90000000`. Kernel Kconfig enforces `CONFIG_DEBUG_INFO_NONE=y`.

---

## 3. Four-Tier Lossless `mmdebstrap` Trimming

To cut footprint without breaking `dpkg -V` or online `apt install`, rootfs builds use `mmdebstrap --variant=apt`:

> **Why `--variant=apt`?** Debian's default/important variants pull in full `perl` (~28 MiB uncompressed) and unneeded utilities. `--variant=apt` installs only `Essential: yes` + `apt` + `gpgv`, then adds curated packages strictly by Feature.

### Persistent Slimming Policies (Preserved for Online `apt` Operations)

1. **No weak dependencies** (`/etc/apt/apt.conf.d/01norecommends`): Disables `Install-Recommends` and `Install-Suggests`.
2. **Persistent doc/locale exclusion** (`/etc/dpkg/dpkg.cfg.d/01nodoc`): Uses `path-exclude` to strip `/usr/share/doc/*` (keeping `copyright` for license compliance), `/usr/share/man/*`, `/usr/share/info/*`, `/usr/share/locale/*` (keeping `C.UTF-8`), `/usr/include/*`, and static `*.a` libraries.
3. **Compressed APT indexes & no translation packs** (`/etc/apt/apt.conf.d/02compress-indexes`): Enables `Acquire::GzipIndexes "true";` and `APT::Acquire::Languages "none";`, shrinking `apt update` indexes on disk from ~95 MiB to **~14 MiB** (~3× faster parsing). Lists and `.deb` caches are purged before packing.
4. **Compact `initramfs`, flash wear protection & high compression**:
   - `packages/initramfs-overlay-ubi/hooks/overlay-ubi` sets `PREREQ="udev"` and strips the ~`13.5 MiB` uncompressed `hwdb.bin` (removing pre-existing BusyBox hardlinks before `copy_exec` so real `util-linux` `losetup` is preserved), trimming `trixie` `.itb` images by ~`1.7 MiB`.
   - `journald` sets `Storage=volatile` and `RuntimeMaxUse=8M` (zero journal wear on NAND).
   - `CONFIG_ZRAM=m` provides compressed RAM swap to prevent OOM during large `dpkg` unpacks without touching flash.
   - SquashFS flags: `mksquashfs -comp xz -b 256K -Xbcj arm -noappend` (ARM BCJ filter significantly boosts ratio).
   - `rootfs_data` UBIFS mount option: `-o compr=zstd`.

---

## 4. Measured Production Image Sizes (FIT `.itb`, Gate `<= 58.00 MiB`)

All 6 production images have passed Gates 3 & 4 (uncompressed raw `Image` = `17.14 MiB`, well within `<= 36.00 MiB`):

| Image (Suite × Board) | Kernel (`Image.gz`) + DTB | `initramfs.cpio.xz` | SquashFS (`rootfs`) | Total FIT `.itb` | Headroom under `58 MiB` | `rootfs_data` / Reserve |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `bookworm` × `HG5382A` | `6.90 MiB` | `4.15 MiB` | `37.98 MiB` | **`49.04 MiB`** | `8.96 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `bookworm` × `HG5585F-CT` | `6.90 MiB` | `4.14 MiB` | `39.68 MiB` | **`50.73 MiB`** | `7.27 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `bookworm` × `HG5585F-CU` | `6.90 MiB` | `4.14 MiB` | `39.68 MiB` | **`50.73 MiB`** | `7.27 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5382A` | `6.90 MiB` | `6.17 MiB` | `39.95 MiB` | **`53.04 MiB`** | `4.96 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5585F-CT` | `6.90 MiB` | `6.16 MiB` | `41.73 MiB` | **`54.80 MiB`** | `3.20 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5585F-CU` | `6.90 MiB` | `6.16 MiB` | `41.73 MiB` | **`54.80 MiB`** | `3.20 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |

> Exact byte counts, `/images/rootfs` alignment offsets, and SHA256 digests are recorded in [06. M1 End-to-End Acceptance Report](06-acceptance-report.md).

---

## 5. Preventing OverlayFS Cross-Version Upperdir Shadowing

Running `apt install` on a writable OverlayFS and later flashing a newer SquashFS image creates a classic state-tearing risk: stale `/var/lib/dpkg/status` or shared libraries in `upperdir` **shadow** the new lowerdir, breaking binaries or `dpkg`. Online kernel upgrades written to `/boot` would also be ignored by U-Boot.

DROS eliminates both issues with three coordinated safeguards:

1. **APT pinning on kernel-layer packages** (`/etc/apt/preferences.d/00-hold-kernel`): Pins `linux-image-*`, `linux-headers-*`, `airoha-pon-modules`, `airoha-pon-modules-*`, `airoha-mt76-modules`, `airoha-mt76-modules-*`, and `initramfs-overlay-ubi` at `Pin-Priority: -1` (updated only atomically via `fit-sysupgrade`).
2. **Immutable build fingerprint (`/etc/image-id`)**: Every build stamps a unique `BUILD_ID` (e.g. `trixie-6.18-fiberhome_hg5382a-<timestamp>`) into SquashFS.
3. **Automatic `initramfs` reconciliation** (`scripts/local-bottom/overlay-ubi`):
   - Compares `/run/rom/etc/image-id` against `/run/overlay/upper/.base-image-id`.
   - **Match**: Mounts OverlayFS normally with zero changes.
   - **Mismatch (cross-version upgrade detected)**:
     1. Preserves `/var/backups/apt-manual.list` created by `fit-sysupgrade` before flashing.
     2. Copies only user state: `/etc` (excluding `/etc/ld.so.cache` and `/etc/image-id`), `/root`, `/home`, and any extra paths listed in `/etc/sysupgrade.conf` (falling back to `${rom}/etc/sysupgrade.conf` if unmodified).
     3. Purges stale OS layers (`/usr`, `/lib`, `/lib64`, `/bin`, `/sbin`, `/var/lib/dpkg`, `/var/lib/apt`, `/etc/ld.so.cache`) and records the new `image-id` in `upper/.base-image-id`.
     4. After reboot, running `apt-restore-packages` reinstalls previously manually installed packages against the new base image.
