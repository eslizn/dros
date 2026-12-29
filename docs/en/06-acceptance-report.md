# 06. DROS M1 End-to-End Acceptance Report

> **Language / 语言**：[简体中文](../06-acceptance-report.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

> **Date**: 2026-12-28 (including post-M1 optimization matrix re-verification)
> **Verdict**: **All 4 end-to-end acceptance gates (Gates 1–4) passed 100% (6/6 production FIT `.itb` images + automated dual-suite QEMU acceptance)**.
> **Kernel baseline (M1 snapshot)**: Linux `6.18.67-dros-an7581` (`arm64`, 294 three-layer zero-fuzz patches; single kernel `.deb` shared across Debian 12 `bookworm` and Debian 13 `trixie`). *Note: This report records the initial M1 6-image snapshot; `upstreams.lock.yaml` has since advanced via the `latest-lts` pipeline to Linux `6.18.71-dros-an7581`, direct `openwrt/mt76` (`467ae2e3f190`), and `linux-firmware` (`20261224`), re-verified across Gates 1–4.*
> **Evidence directory**: `build/verify/` (`gate1/audit-final.txt`, `gate2/audit.txt`, `gate2/userspace-final.txt`, `gate3/audit-final.txt`, `qemu-trixie-hg5382a/qemu-console.log`, `qemu-bookworm-hg5585f-ct/qemu-console.log`).

---

## 1. Summary

| Gate | Scope | Status | Key Metrics |
| :--- | :--- | :---: | :--- |
| **Gate 1** | Repo validation, `ruff`, `pytest`, `shellcheck -s sh`, GitHub Actions YAML | **PASS** | `validate` 0 errors; `ruff` 0 errors; `pytest` **19/19** passed; **8/8** POSIX `sh` scripts 0 warnings; 0 invalid `inputs.*` expressions |
| **Gate 2** | ARM64 `Image` / 3×DTB / out-of-tree `modinfo` / NPU hardening / Rust binaries | **PASS** | Raw `Image` **17.14 MiB** (`≤ 36 MiB`); 3 valid `.dtb`s; `mt7915e.ko` exposes `wed_enable`/`npu_enable`; `en7581_MT7916_npu_rv32.bin` diff confirms 3-stage RV32 hardening; `airoha-pond`/`ponctl` stripped `ARM aarch64` |
| **Gate 3** | **6** production FIT `.itb` images: dual memory gates, `hwdb.bin` removal, real `util-linux` `losetup`, `fdtget` alignment | **PASS** | All 6 `.itb` **`≤ 58 MiB`** (`49.04–54.80 MiB`, headroom `3.20–8.96 MiB`); `hwdb.bin=0`, `udevadm=2`, non-BusyBox `losetup`; 4 KiB-aligned `/images/rootfs`; exact per-board firmware/Wi-Fi split |
| **Gate 4** | Automated `dros_build verify qemu` across both suites (`trixie` `hg5382a` + `bookworm` `hg5585f-ct`) | **PASS** | `PID 1 = systemd`; `uboot-an758x` full-disk `rootfs_data` first-boot auto-resize (`1480 -> 959 LEBs`, `avail_eraseblocks = 521`); zero `-EBUSY` races; live atomic `fit-sysupgrade`, double `--rollback` (`v2 -> v1 -> v2`), and `reconcile_upper_version` all passed |

---

## 2. Upstream Baselines & Patch Queue (Zero-Fuzz)

| Component | Path / Source | Version / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.67` | `build/sources/linux-6.18.67.tar.xz` | SHA256 `5101aecb9198c8153f6915b5f5186333b8e5f01b7f19ae465f39c14dc3a0a54c` |
| `pbs05/ponwrt` | `build/sources/ponwrt` | `c2dec6dfb81255ba739eec13f186573318316fb8` |
| `pbs05/openwrt-pon-drivers` | `build/sources/openwrt-pon-drivers` | `bea1486fc63c4ad4c381fb179848b64b1a64e04b` |
| `pbs05/openwrt-pon-userspace` | `build/sources/openwrt-pon-userspace` | `c5c145a5dd551d78ae4627b3257d3809ffdff` |
| `pbs05/mt76` | `build/sources/airoha-mt76` | `5971819bec208570ae56cb391b5a9ee3a2d89101` |
| `linux-firmware` | `build/sources/linux-firmware/` | `airoha/en7581_npu_{data,rv32}.bin`, `mediatek/mt7916_{wa,wm,rom_patch}.bin` |

Three-layer patch queue (`targets/airoha/an7581/patches/6.18/`) verified via `verify_patch_queue_clean()` (**294 patches, 0 fuzz, 0 offset**):
- `00-mainline-backports`: **79** patches (with `X-Upstream-Commit`; excludes `fitblk` patch `510`, `mtk_bmt`, and OpenWrt boot hacks)
- `10-upstream-ponwrt`: **213** patches (with `X-Upstream-Commit`; excludes unrelated Realtek PHY and `mtk_bmt` patches)
- `20-custom`: **2** patches (`001-arm64-dts-airoha-build-fiberhome-dtbs.patch`, `002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`)

Synced device trees: 37 `an7581*.dts(i)` / `an758x*.dtsi` files under `targets/airoha/an7581/dts/`.

---

## 3. Gate 1: Static Checks, CLI & Unit Tests

Unified CLI (`tools/dros_build/cli.py`) aligned with `.github/workflows/{build-matrix,upstream-sync}.yml`:
- `upstream status | fetch | sync-ponwrt | verify-patches`
- `build kernel | packages | image --board <id> --suite <suite>`
- `verify qemu --image <itb> [--kernel <Image>] [--no-upgrade-test] [--json]`

Final verification output:
- `PYTHONPATH=tools python3 -m dros_build validate` → `OK: validated DROS repository at /home/antigravity/eslizn/dros`
- `ruff check tools` → `All checks passed!`
- `PYTHONPATH=tools pytest -v tools/tests` → **`19 passed`** (`test_dros_build.py`: 7, `test_m1_pipeline.py`: 12 — covers `verify qemu` CLI, `hwdb.bin` stripping, `udevadm`/`losetup` protection, empty-volume resize, and `--rollback`)
- `shellcheck -s sh` → **8/8 scripts passed with 0 warnings**:
  1. `features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook`
  2. `packages/airoha-pon-userspace/libexec/pon-line-init`
  3. `packages/fit-ubi-upgrade/sbin/fit-sysupgrade`
  4. `packages/initramfs-overlay-ubi/hooks/overlay-ubi`
  5. `packages/initramfs-overlay-ubi/sbin/apt-restore-packages`
  6. `packages/initramfs-overlay-ubi/scripts/dros-ubi`
  7. `packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi`
  8. `tools/hw-probe/extract-voip-hw.sh`
- Workflow YAML job-level `if:` expressions verified (fixing the invalid `inputs.build_images` seen in run `#52241192119`):
  - `build-matrix.yml:validate`: `if=''`
  - `build-matrix.yml:build-kernel`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"`
  - `build-matrix.yml:build-image`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"` (includes `mtd-utils cpio xz-utils` and `verify qemu`)
  - `upstream-sync.yml:check-upstreams`: `if=''`
  - `upstream-sync.yml:verify-patches`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.verify_patches == 'true'"`

---

## 4. Gate 2: Kernel, DTBs, Out-of-Tree Modules, NPU Firmware & Rust Binaries

### 4.1 Artifacts & SHA256

#### Kernel & DTBs (`build/kernel/artifacts/`)

| File | Bytes | MiB | SHA256 | Notes |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `17,969,664` | `17.14` | `3f7fcfb349ebfa76a30961ae2c50a3768033eb1098b8c57d62d0e70e37560320` | `≤ 36 MiB` (`37,748,736` B) PASS |
| `Image.gz` | `7,213,779` | `6.88` | `f281c9177dfd0da983210030fc25cee898f0ce76b56de5d100ce89f930b23f5a` | gzip-compressed kernel |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a airoha,an7581 airoha,en7581` / `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `fiberhome,hg5585f-ct airoha,an7581 airoha,en7581` / `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `fiberhome,hg5585f-cu airoha,an7581 airoha,en7581` / `FiberHome HG5585F CU` |

#### Kernel / Module / Firmware `.deb`s (`build/debs/kernel/`)

| File | Bytes | SHA256 | Control Fields |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.67-dros-an7581_6.18.67-1_arm64.deb` | `8,968,248` | `dd605548ddf57ea33f0e307be6f96cc4a27d2263f92e1e621e6c8e7287d4c2d8` | `Provides: linux-image-dros-an7581`; no `build`/`source` symlinks |
| `airoha-pon-modules_6.18.67-1_arm64.deb` | `48,460` | `84f3a50a77c3129e22fc701378d6c6a4bb25b2cb98c3a65859bbd65b5ca01054` | `Depends: linux-image-6.18.67-dros-an7581` |
| `airoha-mt76-modules_6.18.67-1_arm64.deb` | `123,564` | `6cf5f0b8e22b8ad83be1460dfb8b2b2c31f8ac9ad37c365d2ab00c9e7ddb6ed3` | `Depends: linux-image-6.18.67-dros-an7581`; installs to `updates/airoha-mt76/` |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,928` | `3ca61d562f9e5a448843ea0b9ddbf91f6716263321c228716b00527116fb15fa` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,872` | `fc66e1efa3b0aa78ae47e0a96d0b23d75b360d4f0f1e965a4802d9c96489c78f` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |

#### Userspace `.deb`s (`build/debs/userspace/`, Rebuilt in Optimization Round)

| File | Bytes | SHA256 | Control Fields |
| :--- | ---: | :--- | :--- |
| `airoha-pon-userspace_0.3.0-dros1_arm64.deb` | `297,908` | `ad33bf9a8c59c268f68edfbe471fafc144b670ac9b1ede760d8aab8f14fc5ba1` | `Depends: iproute2, airoha-pon-modules` |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `5,212` | `967f3b0ab75eb2c9d3c74e90cda038ea4f827e0a22bf8ba03bc02d9c115ff0c4` | `PREREQ="udev"`, strips `hwdb.bin`, copies `udevadm`, prevents BusyBox `losetup` shadowing, full-disk `rootfs_data` auto-resize & UBI retry |
| `fit-ubi-upgrade_0.1.0_all.deb` | `2,916` | `a419de219d56038ac1ef059199266224cfc576b404d71317b05fe5cd8fa3d0d1` | `Depends: mtd-utils, device-tree-compiler`; atomic `--rollback` and `retry_ubi_cmd` |

### 4.2 Key Kernel Module `modinfo` Highlights

All `.ko` files are `ELF 64-bit LSB relocatable, ARM aarch64` with `vermagic: 6.18.67-dros-an7581 SMP preempt mod_unload aarch64`:

- `airoha-xpon.ko` (`extra/`): `depends: airoha-pon-frontend-core`, `alias: of:N*T*Cairoha,an7581-xpon-mac`; exposes `xgpon_stock_bwmap`, `rx_mbi_threshold`, `serial_number`, `registration_id`.
- `airoha-paged-bosa.ko` (`extra/`): matches `fiberhome,hg5x-bosa`, `uxfastic,ux3363`, `semtech,gn28l95`.
- `airoha-en7572.ko` (`extra/`): matches `airoha,en7572`.
- `mt7915e.ko` (`updates/airoha-mt76/`): covers PCI `14c3:7916` and exposes `wed_enable`, `npu_enable`, `npu_fast_flag`, `npu_intra_bss_offload`, `npu_fin_relearn`, `wed_red_enable`.
- `an7581-pcm.ko` (`kernel/sound/soc/airoha/`): matches `airoha,an7581-pcm`.
- `nandsim.ko` (`kernel/drivers/mtd/nand/raw/`): used for Gate 4 256 MiB Parallel NAND simulation.

### 4.3 NPU Firmware Hardening (3-Stage RV32 TDMA Pass)

- Wired `en7581_npu_data.bin`: `0e742e7bef0d8f4c1537d7c17de9b601274e42b18660dfde6deba81ac395c761`
- Wired `en7581_npu_rv32.bin`: `6e7b9cb9769398d5c0a603d758626719ee83610e0dd2a5bc0b66258e2ad1057f`
- MT7916 `en7581_MT7916_npu_data.bin`: `11013d492120f406586413bad2689305f2713da2f0ebdde21feaf03fc93b0e3a`
- MT7916 `en7581_MT7916_npu_rv32.bin`:
  - Stock input: `d74aa2f81214fda24725529a6000bb05c22c2da6f40dfd63f0c20ef067db08af`
  - Hardened output (`tdma_length_guard.py -> pipeline_order.py -> tdma_enqueue_lock.py`): `c2ac0920cf8ba5cf9a3168335ab0557d04cf83afc5090b40afaff207c3140339` (**diff verified**)

### 4.4 Rust Userspace Binaries (`qemu-aarch64-static`)

- `/usr/sbin/airoha-pond` (`594,768` B) and `/usr/sbin/ponctl` (`398,064` B): stripped `ARM aarch64` PIE executables; `/usr/bin/pondctl -> ../sbin/airoha-pond`.
- Verified `airoha-pond --help`, `ponctl --help`, and `airoha-pond --config etc/airoha-pon/pon.conf --line line0` (`PON agent selected OMCI: line=line0 interface=omci0 mode=driver-default`).

---

## 5. Gate 3: FIT `.itb` Gates & SquashFS / FHS Audit

### 5.1 All 6 Production Images (`out/`, Hard Gate `≤ 58.00 MiB` / `60,817,408` B)

| Image | Size (Bytes / MiB) | Headroom | `load` / `entry` | `kernel_gz` | `dtb` | `initramfs` | `rootfs` (`pos` + `size`) | SHA256 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| `dros-trixie-6.18-fiberhome_hg5382a.itb` | `55,611,392` (`53.04 MiB`) | `4.96 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `6,472,708` | `13721600` + `41889792` | `f6abecdc920e59b7fbf2c76544e1b13f5f024a89450e5d388779fc15f031a774` |
| `dros-trixie-6.18-fiberhome_hg5585f-ct.itb` | `57,466,880` (`54.80 MiB`) | `3.20 MiB` | `0x8a000000` | `7,213,779` | `24,248` | `6,463,884` | `13713408` + `43753472` | `c7c53973ec89127cafcea2d77cb5e391236c32ae75fd619276ad627081a460e0` |
| `dros-trixie-6.18-fiberhome_hg5585f-cu.itb` | `57,466,880` (`54.80 MiB`) | `3.20 MiB` | `0x8a000000` | `7,213,779` | `23,926` | `6,463,756` | `13713408` + `43753472` | `6cc778976b6fcd19141b34b29be011cd276dc80699095a6c03c5773ce51abcf5` |
| `dros-bookworm-6.18-fiberhome_hg5382a.itb` | `51,425,280` (`49.04 MiB`) | `8.96 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `4,350,744` | `11599872` + `39825408` | `ec6a76b6042f9ce4baf0b9f952de891b8fd847df8fec30cf939968afdfbdd39f` |
| `dros-bookworm-6.18-fiberhome_hg5585f-ct.itb` | `53,198,848` (`50.73 MiB`) | `7.27 MiB` | `0x8a000000` | `7,213,779` | `24,248` | `4,338,724` | `11587584` + `41611264` | `5a127de5f4542b977d2ebeb4ad5cb2b01de9a0f3fbc43032c42cb41c8e5f4f1c` |
| `dros-bookworm-6.18-fiberhome_hg5585f-cu.itb` | `53,198,848` (`50.73 MiB`) | `7.27 MiB` | `0x8a000000` | `7,213,779` | `23,926` | `4,337,704` | `11587584` + `41611264` | `85a0d6e295ce6136ab0a3ccac27159e1b040c53621fad6142b5f9112e71efd59` |

> **Size optimization**: Setting `PREREQ="udev"` and stripping the ~`13.5 MiB` uncompressed `hwdb.bin` in `packages/initramfs-overlay-ubi/hooks/overlay-ubi` shrank `trixie` `initramfs.cpio.xz` from ~`7.84 MiB` to `6.16–6.17 MiB`, saving ~**`1.7 MiB`** per `.itb` (`hg5382a` `54.71 -> 53.04 MiB`, `hg5585f-ct/cu` `56.51 -> 54.80 MiB`, headroom **`3.20–4.96 MiB`**). `bookworm` sits at **`49.04–50.73 MiB`** (**`7.27–8.96 MiB`** headroom). All 6 `initramfs` archives verified `hwdb.bin=0`, `udevadm=2`, and real `util-linux` `losetup` (`199,120 B` Trixie / `133,384 B` Bookworm).

### 5.2 Unpack & FHS Audit (6/6 PASS)

- **Forbidden items absent**: Zero `/usr/bin/python*`, `/etc/dros`, `/etc/config`, `/etc/board.json`, `/etc/pon`; `systemd-resolved` absent; `dpkg --audit` empty; `/boot/{vmlinuz,initrd.img}-*` and APT `.deb` caches purged.
- **Required FHS & hardening present**: `/etc/airoha-pon/pon.conf`, `/etc/dnsmasq.conf`, `/etc/nftables.conf` (with `/etc/nftables.d/10-pon0.nft`), `20-br-lan.netdev` (`MACAddressPolicy=none`), `01nodoc`, `02compress-indexes`, `00-hold-kernel` (including bare `airoha-pon-modules` & `airoha-mt76-modules`), `/etc/image-id`, `airoha-pond`, `ponctl`, `fit-sysupgrade` (`ubirename`, `--rollback`, `retry_ubi_cmd`), `/usr/bin/login`, `ubirename`, and `overlay-ubi` (`ubi_has_staging_reserve`, `overlay_dir_is_empty`).
- **Exact per-board split**:
  - `hg5382a` (`trixie`/`bookworm`): only `en7581_npu_{data,rv32}.bin`; no MT7916 firmware, `mediatek/`, `hostapd`, or `mt7915e.ko`.
  - `hg5585f-ct`/`hg5585f-cu` (`trixie`/`bookworm`): only `en7581_MT7916_npu_{data,rv32}.bin`, the exact 3 `mediatek/mt7916_{rom_patch,wa,wm}.bin` blobs, `hostapd`, and `updates/airoha-mt76/mt7915e.ko`.

---

## 6. Gate 4: Automated Dual-Suite QEMU `aarch64` + `nandsim` Acceptance

Acceptance is automated via `python3 -m dros_build verify qemu` (`tools/dros_build/qemu_verify.py`). It passes `dros.nandsim_uboot_full_data=1` by default to emulate `uboot-an758x`'s initial full-disk empty `rootfs_data` volume and checks auto-resize, active services, `nft -c`, `airoha-pond`/`ponctl`, `apt` `-1` pinning, live atomic `fit-sysupgrade`, double `--rollback` (`v2 -> v1 -> v2`), and `reconcile_upper_version`.

### 6.1 Dual-Suite Results Matrix

| Check | `trixie` × `fiberhome_hg5382a` | `bookworm` × `fiberhome_hg5585f-ct` |
| :--- | :---: | :---: |
| Console log | `build/verify/qemu-trixie-hg5382a/qemu-console.log` | `build/verify/qemu-bookworm-hg5585f-ct/qemu-console.log` |
| `pid1` | `systemd` | `systemd` |
| `overlay_mount` | `ok` (SquashFS + UBIFS `compr=zstd`) | `ok` (SquashFS + UBIFS `compr=zstd`) |
| `simulate_uboot_full_data` | `true` (`1480 -> 959 LEBs`, `182.1 -> 118.0 MiB`) | `true` (`1480 -> 959 LEBs`, `182.1 -> 118.0 MiB`) |
| `avail_eraseblocks` | **`521`** (`>= 500`) | **`521`** (`>= 500`) |
| `services` / `nft -c` | `ok` (`systemd-networkd`/`ssh`/`nftables` `active`) | `ok` (`systemd-networkd`/`ssh`/`nftables` `active`) |
| `pon_tools` | `ok` (`POND_OK` / `PONCTL_OK` / OMCI) | `ok` (`POND_OK` / `PONCTL_OK` / OMCI) |
| `apt_hold` | `ok` (`Pin-Priority: -1`) | `ok` (`Pin-Priority: -1`) |
| `fit_sysupgrade` | `ok` (`fit.new` `432 LEBs` / `53.1 MiB`, `SYSUPGRADE_RC=0`) | `ok` (`fit.new` `413 LEBs` / `50.8 MiB`, `SYSUPGRADE_RC=0`) |
| `rollback_roundtrip` | `ok` (`RB1_RC=0` → `v1`, `RB2_RC=0` → `v2`) | `ok` (`RB1_RC=0` → `v1`, `RB2_RC=0` → `v2`) |
| `reconcile_upper_version` | `ok` (config kept, `STALE_PURGED=yes`, `APT_PRESERVED=yes`) | `ok` (config kept, `STALE_PURGED=yes`, `APT_PRESERVED=yes`) |
| UBI `-EBUSY` errors | **0** | **0** |

### 6.2 First-Boot Full-Disk `rootfs_data` Auto-Resize Excerpt

```text
Volume ID 0, size 521 LEBs (67221504 bytes, 64.1 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "fit", alignment 1
Set volume size to 190955520
Volume ID 1, size 1480 LEBs (190955520 bytes, 182.1 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "rootfs_data", alignment 1
[   14.858077] UBIFS (ubi0:1): default file-system created
[   14.882455] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
overlay-ubi: resizing full-disk rootfs_data to reserve 64 MiB for atomic upgrades
[   14.963999] UBIFS (ubi0:1): un-mount UBI device 0
Volume ID 1, size 959 LEBs (123734016 bytes, 118.0 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "rootfs_data", alignment 1
[   15.536703] UBIFS (ubi0:1): default file-system created
[   15.541079] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
AVAIL_LEBS=521
```

> **Note**: Because `nandsim` lives in RAM, a cold reboot wipes it. `verify qemu` therefore runs full-disk auto-resize, live `fit.new` → `ubirename` upgrade, double `--rollback` round-trip (mounting the swapped `fit` volume to inspect `/etc/image-id`), and `reconcile_upper_version` against the new SquashFS inside the same guest boot.

---

## 7. Real Defects Discovered & Fixed (10 Items)

| # | Stage | Root Cause | Fix |
| :---: | :--- | :--- | :--- |
| 1 | Pre-audit | `fit-sysupgrade` checked `/images/kernel` while `fit_image.py` emits `/images/kernel-1` | Accept both `/images/kernel-1` and `/images/kernel` |
| 2 | Pre-audit | `preserve_sysupgrade_paths()` read only `upper/etc/sysupgrade.conf` | Fall back to `${rom}/etc/sysupgrade.conf` |
| 3 | Gate 1 | `test_dros_build.py:70` `copytree` copied ~5 GiB `build/` | Ignore `"build", "out", ".pytest_cache", ".ruff_cache"` |
| 4 | Gate 1/4 | `00-hold-kernel` missed bare `airoha-pon-modules` / `airoha-mt76-modules`; two feature YAMLs used legacy Kconfig names | Added bare package pins and updated `CONFIG_PHY_AIROHA_AN7581_USB` / `CONFIG_NET_AIROHA_SOC_WED` + `CONFIG_NET_MEDIATEK_WED_COMMON` |
| 5 | Gate 4 | `setup_nandsim_fit()` hardcoded `/dev/mtd1` (`mtd2` under QEMU `-M virt`); Trixie removed `Essential: yes` from `login` | Added dynamic `find_mtd_index()` and explicitly included `login` in `rootfs.py` |
| 6 | Gate 4 | Live `ubiblock0_0` blocked `ubiupdatevol` with `-EBUSY`; `--variant=apt` omitted `netbase` so `nftables.conf` failed on `ipv6-icmp` | Reserved `64 MiB` free LEBs + switched to `fit.new`/`ubirename`; switched `nftables.conf` to built-in `icmpv6` |
| 7 | Optimization | Debian 12 `bookworm` predates split `firmware-mediatek` | Excluded `firmware-mediatek` in `suites/bookworm/suite.yaml` (`rootfs.py` injects `mt7916_*.bin` directly) |
| 8 | Optimization | `systemd-udevd` probed `/dev/ubi0_X` right after `ubimkvol`, racing `UBI_EXCLUSIVE` ops (`-EBUSY` / `error 16`) | Added `udevadm` to hook and `settle_udev` + 6-attempt `retry_ubi_cmd` / `stream_fit_to_ubi` (0 `-EBUSY` in both QEMU runs) |
| 9 | Optimization | Mainline Linux `fs/ubifs/sb.c` auto-formats empty dynamic UBI volumes on `mount -t ubifs`, bypassing resize | Added post-mount `overlay_dir_is_empty()` check to shrink and recreate full-disk `rootfs_data` reserving `64 MiB` |
| 10 | Optimization | `PREREQ="udev"` ordered `hooks/overlay-ubi` after `zz-busybox`, keeping BusyBox `losetup`; Bookworm `/tmp` on `overlay` caused recursive copy in `qemu_verify.py` | Removed existing `${DESTDIR}/{sbin,usr/sbin}/${tool}` before `copy_exec`; removed `/tmp/v2.itb` post-upgrade and staged reconcile in `/run/ov-test` (`tmpfs`) |

In addition, `targets/airoha/an7581/patches/6.18/20-custom/002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch` captures the `.pcm_new` → `.pcm_construct` fix for clean reproducible rebuilds.

---

## 8. Follow-Up Status

1. **Pending real hardware**: Validate cold boot, `uboot-an758x` Web Recovery round-trips, `factory` optical calibration, and MT7916 EEPROM reads on physical FiberHome `HG5382A` / `HG5585F-CT` / `HG5585F-CU`. See [07-flashing-and-operations.md](07-flashing-and-operations.md).
2. **Completed & verified**: `uboot-an758x` full-disk `rootfs_data` first-boot `64 MiB` auto-reserve, `fit-sysupgrade --rollback`, and automated `dros_build verify qemu`.
3. **Completed & verified**: Trixie `initramfs` `hwdb.bin` stripping widened headroom on `hg5585f-ct/cu` from `1.49 MiB` to **`3.20 MiB`** (`hg5382a` to **`4.96 MiB`**).
