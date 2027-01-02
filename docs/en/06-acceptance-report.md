# 06. DROS End-to-End Acceptance Report (Debian 12 `bookworm` · Pure-C11 Zero-Rust)

> **Language / 语言**：[简体中文](../06-acceptance-report.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

> **Date**: 2027-01-02
> **Verdict**: **All 4 end-to-end acceptance gates (Gates 1–4) passed 100%** (standardized on Debian 12 `bookworm` LTS, fixed Bookworm `glibc 2.36` ABI compatibility and `zramswap` `ALGO=zstd`, included `router-buttons` + `hwmon` + FIT `loadables = "rootfs"` + embedded NPU firmware in `initramfs`, and passed live QEMU `aarch64` `nandsim` verification).
> **Kernel baseline**: Linux `6.18.71-dros-an7581` (`arm64`, 294 three-layer zero-fuzz patches; single kernel `.deb` shared across all boards on the SoC).
> **Evidence log**: `build/verify/qemu-bookworm-hg5382a/qemu-console.log`.

---

## 1. Summary

| Gate | Scope | Status | Key Metrics |
| :--- | :--- | :---: | :--- |
| **Gate 1** | Host C11 ASan/UBSan, `validate`, `ruff`, `pytest`, `shellcheck -s sh`, 3-layer Zero-Fuzz patch check & residual audits | **PASS** | `pon-userspace` & `router-buttons` ASan/UBSan 0 warnings/errors; `validate` OK (`1` kernel job / `3` image jobs); `ruff` 0 errors; `pytest` **60/60** passed; `shellcheck -s sh` 0 warnings; **294/294** patches 0 fuzz 0 offset |
| **Gate 2** | Zero-`pbs05` & zero-Rust cross-build, `GLIBC <= 2.36` ABI gate | **PASS** | `pond` / `ponctl` / `router-buttond` max dynamic symbol version **`GLIBC_2.34`** (`__isoc23_* = 0`); `pon-userspace` `.deb` **67,162 B**, `router-buttons` `.deb` **6,948 B** |
| **Gate 3** | `fiberhome_hg5382a` (`bookworm`, `6.18`) FIT `.itb` rebuild, dual memory gates, `4096 B` alignment, and SquashFS / `initramfs` audit | **PASS** | `.itb` **50,556,928 B (48.21 MiB)** `≤ 58 MiB` (**9.79 MiB** headroom); uncompressed `Image` **18,035,200 B (17.20 MiB)** `≤ 36 MiB`; `loadables = "rootfs"`; 4 KiB-aligned components; `initramfs` embeds `en7581_npu_{data,rv32}.bin` (`hwdb.bin=0`); `/etc/default/zramswap` sets `ALGO=zstd`; zero Python or forbidden paths |
| **Gate 4** | Live `dros_build verify qemu` (`aarch64` `nandsim`) boot, `zram0`, exit code `78` check, atomic upgrade & rollback | **PASS** | `PID 1 = systemd`; full-disk `rootfs_data` auto-resize (`1480 -> 959 LEBs`, `avail_eraseblocks = 521`); `zramswap.service` enabled `248372k` `zstd` swap; `router-buttons.service` started cleanly; sole failed unit `pond@line0.service` (`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`); `fit-sysupgrade` (`392 LEBs`), double `--rollback`, `reconcile_upper_version` OK; `-EBUSY = 0` |

---

## 2. Upstream Baselines & Three-Layer Patch Queue (Zero-Fuzz)

| Component | Path / Source | Version / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.71` | `build/sources/linux-6.18.71.tar.xz` | Upstream `kernel.org` LTS baseline (`6.18` stream) |
| Debian `12` (`bookworm`) | `suites/bookworm/suite.yaml` | Sole enabled suite (`debian_channel: lts`) |
| `openwrt/openwrt` | `upstreams.lock.yaml` (direct) | `40216cca3332c8b60d73af2645280007caf796a6` |
| `openwrt/mt76` | `build/sources/airoha-mt76` | `467ae2e3f190` (pinned in `upstreams.lock.yaml`) |
| `linux-firmware` | `build/sources/linux-firmware/` | `20261224` (`airoha/en7581_npu_{data,rv32}.bin`, etc.) |
| `airoha-pon-modules` | Internalized `packages/airoha-pon-modules/` | `GPL-2.0-only` (see `packages/airoha-pon-modules/ORIGIN.md`) |
| `airoha-npu-firmware` blobs | Internalized `packages/airoha-npu-firmware/blobs/` | `data`: `11013d49...b0e3a`; stock `rv32`: `d74aa2f8...08af` |
| `pon-userspace` | Internalized pure ISO C11 `packages/pon-userspace/` | `0.4.0-1` (no Rust/Cargo, POSIX.1-2008, `GLIBC_2.34`) |
| `router-buttons` | Internalized pure ISO C11 `packages/router-buttons/` | `0.1.0-1` (`/usr/libexec/router-buttond`, no extra CLI, `GLIBC_2.34`) |

Three-layer patch queue (`targets/airoha/an7581/patches/6.18/`) verified via `dros_build upstream verify-patches` against a clean `build/sources/linux-6.18.71.tar.xz` tree: **`294` patches zero fuzz, zero offset** (`00-mainline-backports`: 79, `10-openwrt-bsp`: 213, `20-custom`: 2).

---

## 3. Gate 1: Host C11 ASan/UBSan, Static Checks & Unit Tests

- `make -C packages/pon-userspace clean test-asan`: **0 warnings, 0 ASan/UBSan errors** (`test_core_hal` + `test_proto` passed).
- `make -C packages/router-buttons clean test-asan`: **0 warnings, 0 ASan/UBSan errors** (`test_router_buttons: PASS`).
- `PYTHONPATH=tools python3 -m dros_build validate` → `OK: validated DROS repository at /home/antigravity/eslizn/dros`.
- `PYTHONPATH=tools python3 -m dros_build matrix list --json` → `1` kernel job (`6.18`) + `3` `bookworm` image jobs.
- `ruff check tools` → `All checks passed!`.
- `shellcheck -s sh docker/entrypoint.sh tools/docker-build.sh` → **0 warnings, 0 errors**.
- `PYTHONPATH=tools pytest -v tools/tests` → **`60 passed`** (including negative assertions rejecting removed suites, `GLIBC_2.38` gate rejection, zero `_GNU_SOURCE` enforcement, and `zramswap` `ALGO=zstd` check).

---

## 4. Gate 2: Kernel & `.deb` Package Artifacts (`GLIBC <= 2.34`)

### 4.1 Kernel & DTB Artifacts (`build/kernel/artifacts/`)

| File | Bytes | MiB | SHA256 | Gate |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `18,035,200` | `17.20` | `b44bf0fc252478759ca6efdb821535ce0eeefa6ef0a09ab3d2c48233ac2c4a8d` | `≤ 36 MiB` (`37,748,736` B) PASS; `CONFIG_HWMON=y` / `CONFIG_THERMAL_HWMON=y` enabled |
| `Image.gz` | `7,242,413` | `6.91` | `fc2e7ef89d9d5a4860e4e1e071ca978ae4e415274ba462ea0b1bc1ca0f8232e4` | gzip kernel |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `FiberHome HG5585F CU` |

### 4.2 `.deb` Package Inventory (`build/debs/`)

| File | Bytes | SHA256 | Notes |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb` | `9,244,936` | `abfff9f87f40520cda7f6ac2691d3818158226d9976e2ce7d797261623761a34` | Shared kernel package (with `hwmon`/`thermal`) across all boards on SoC |
| `airoha-pon-modules_6.18.71-1_arm64.deb` | `48,476` | `8a63082bc261414026eea02fc139ed62136101c62c8fbf1159932969383febe9` | 4 `.ko`s + `A60993.elf.{pm,dm}` |
| `airoha-mt76-modules_6.18.71-1_arm64.deb` | `123,868` | `530dae081c80500df4f4f2cb7c561cfa61d8c9f990b275e2aace42921986875a` | Official `openwrt/mt76` + 18 local patches (with `hwmon`) |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,932` | `3667e0ee2c825b02a5c5b7bca063ab73d7b5cc75000595f8dce3594e4e14f619` | Wired EN7581 NPU firmware |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,868` | `52bf86a5c4c8a924859b94cc15b6558f240e749785e396f1d491c3ef4cb23b7a` | Hardened MT7916 wireless NPU firmware |
| `pon-userspace_0.4.0-1_arm64.deb` | `67,162` | `e390a28119444557fafa50ac38cccb11906663a565d8c496b242dd8b89e50a12` | Pure C11 POSIX.1-2008 (`GLIBC_2.34`, `__isoc23_* = 0`) |
| `router-buttons_0.1.0-1_arm64.deb` | `6,948` | `33802e31b39d485a3d24c7d3df60a70d1be2ea36d1e36dc61d294fbabf73a9ad` | Pure C11 physical Reset daemon (`GLIBC_2.34`) |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `6,614` | `f43d1fddedcd5a44f94c02dc8e49ff151ee55599c0d308761b53050530d96a2d` | `PREREQ="udev"`, strips `hwdb.bin`, embeds NPU firmware, auto-resize |
| `fit-ubi-upgrade_0.1.0_all.deb` | `3,490` | `2b466cce8f889cbd2b89393f08083daad64b0d0421c67b0111e98fad4d80f997` | Atomic `ubirename` swap and `--rollback` |

### 4.3 `GLIBC` ABI Verification (`aarch64-linux-gnu-objdump -T`)

| Binary | Bytes | Max `GLIBC` Symbol Version | `__isoc23_*` Count |
| :--- | ---: | :--- | :---: |
| `/usr/sbin/pond` | `198,648` | `GLIBC_2.34` (compatible with Bookworm `2.36`) | **0** |
| `/usr/sbin/ponctl` | `67,576` | `GLIBC_2.34` (compatible with Bookworm `2.36`) | **0** |
| `/usr/libexec/router-buttond` | `67,496` | `GLIBC_2.34` (compatible with Bookworm `2.36`) | **0** |

---

## 5. Gate 3: FIT `.itb` Rebuild & `initramfs` / SquashFS Audit

### 5.1 Image Layout & SHA256 (`out/dros-bookworm-6.18-fiberhome_hg5382a.itb`)

| Component | Offset / Params | Bytes / MiB | SHA256 | Gate |
| :--- | :--- | ---: | :--- | :--- |
| Full `.itb` | `load/entry = 0x8c000000`, `loadables = "rootfs"` | `50,556,928` (`48.21 MiB`) | `e8a3e5884e5ebce855481d5c5582676e73010f14c08031621fa737fc15399cde` | `≤ 58.00 MiB` (**`9.79 MiB`** headroom) PASS |
| `/images/kernel-1` (`gzip`) | `pos = 4,096` (`mod 4096 = 0`) | `7,242,413` (`6.91 MiB`) | `fc2e7ef89d9d5a4860e4e1e071ca978ae4e415274ba462ea0b1bc1ca0f8232e4` | raw `Image` `18,035,200` B (`17.20 MiB ≤ 36 MiB`) PASS |
| `/images/fdt-1` | `pos = 7,249,920` (`mod 4096 = 0`) | `21,493` (`0.02 MiB`) | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a` PASS |
| `/images/ramdisk-1` | `pos = 7,274,496` (`mod 4096 = 0`) | `4,241,016` (`4.04 MiB`) | `62cae0567212ae9dc242ac551d951f8b925b6f068e29c49ba07bb923b491f6fb` | `hwdb.bin=0`, `udevadm=1`, real `losetup` (`133,384 B`), embeds `en7581_npu_{data,rv32}.bin` PASS |
| `/images/rootfs` | `pos = 11,517,952` (`mod 4096 = 0`) | `39,038,976` (`37.23 MiB`) | `8a7ba1642afc174c530bab5c65965d4196a0036c128b00b38517cc089daf7212` | 4096 B aligned PASS |

### 5.2 SquashFS `unsquashfs -ll` Audit (5,566 lines)

- **Required entries present**: `/etc/default/zramswap` (`ALGO=zstd`, `PERCENT=50`, `PRIORITY=100`), `/usr/sbin/pond` (`198,648 B`), `/usr/sbin/ponctl` (`67,576 B`), `/usr/bin/pondctl -> ../sbin/ponctl`, `/usr/libexec/router-buttond` (`67,496 B`), `/etc/pon/pon.conf` (`0640`), `/usr/lib/systemd/system/pond@.service`, `/usr/lib/systemd/system/router-buttons.service`, `multi-user.target.wants` symlinks, 4 `airoha-pon-modules` `.ko`s, `A60993.elf.{pm,dm}`, `en7581_npu_*`, `/etc/image-id` (`bookworm-6.18-fiberhome_hg5382a-20270102T010853Z`), and `/usr/sbin/fit-sysupgrade`.
- **Per-board split verified**: wired `hg5382a` contains zero MT7916 firmware, zero `mt7915e.ko`, and zero `hostapd`.
- **Forbidden entries absent**: zero `/usr/bin/python3`, `/usr/lib/python3`, `/etc/dros/`, `/etc/config/`, `/etc/board.json`, `/etc/airoha-pon/`, legacy `airoha-pond`/`airoha-ponctl`/`pon-line-init`, leftover `/boot/{vmlinuz,initrd.img}-*`, or APT `.deb` caches.

---

## 6. Gate 4: Live QEMU `aarch64` + `nandsim` Verification

Command:

```bash
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --work-dir build/verify/qemu-bookworm-hg5382a \
  --json
```

| Check | Status | Measured Value |
| :--- | :---: | :--- |
| `pid1` | PASS | `systemd` (Debian GNU/Linux 12 `bookworm`) |
| `overlay_mount` | PASS | SquashFS + UBIFS `compr=zstd` |
| `simulate_uboot_full_data` | PASS | Full-disk `rootfs_data` auto-resized `1480 -> 959 LEBs` (`182.1 -> 118.0 MiB`) |
| `avail_eraseblocks` | PASS | **`521`** (`64.1 MiB`, `>= 500`) |
| `zramswap` / `router-buttons` | PASS | `zram0` enabled `248372k` swap (`Priority:100`); `router-buttons.service` started cleanly |
| `services` | PASS | `systemd-networkd`/`ssh`/`nftables`/`dnsmasq` `active`; UDP/53 listening; IPv4/IPv6 forwarding `= 1`; `NFT_DRYRUN_PASS` |
| `failed_units` / `pond_boot_unit` | PASS | `["pond@line0.service"]` / `failed:ex_config_78_no_restart` (`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`) |
| `dns` | PASS | Loopback `127.0.0.1:53` A query returned `127.0.0.1` |
| `pon_tools` | PASS | `PON_SVC_ENABLED=enabled`, `POND_OK`, `PONCTL_OK`, `PONDCTL_LINK_OK`, `POND_EXIT=78` |
| `apt_hold` | PASS | `initramfs-overlay-ubi` `Pin-Priority: -1` |
| `fit_sysupgrade` | PASS | `fit.new` `392 LEBs` (`48.2 MiB`), `SYSUPGRADE_RC=0`, `APT_BACKUP=yes` |
| `rollback_roundtrip` | PASS | `RB1_RC=0` → `v1`, `RB2_RC=0` → `v2` |
| `reconcile_upper_version` | PASS | Config preserved, `STALE_PURGED=yes`, `APT_PRESERVED=yes` |
| UBI `-EBUSY` / stale mounts | PASS | **0** / **0** |

Console excerpt (`build/verify/qemu-bookworm-hg5382a/qemu-console.log`):

```text
__BEGIN_SVCS__
SVC_systemd-networkd=active
SVC_ssh=active
SVC_nftables=active
SVC_dnsmasq=active
FAILED_UNITS=1
FAILED_LIST=pond@line0.service
HAS_PON_BIN=1
POND_SVC_ACTIVE=failed
POND_SVC_STATUS=78
POND_SVC_RESULT=exit-code
POND_SVC_NRESTARTS=0
DNS_PORT53=listening
IPV4_FWD=1
IPV6_FWD=1
NFT_DRYRUN_PASS
__RC_SVCS=0__

__BEGIN_PON__
HAS_PON=1
PON_SVC_ENABLED=enabled
POND_OK
PONCTL_OK
PONDCTL_LINK_OK
pond: no PON HAL/device 'pon0' appeared within 1s
POND_EXIT=78
__RC_PON=0__
```

---

## 7. Defects Discovered & Fixed in This Round

| # | Gate | Root Cause | Fix |
| :---: | :--- | :--- | :--- |
| 1 | Gate 4 (`bookworm`) | Ubuntu 24.04 cross-compiler headers enable ISO C23 redirections under `_GNU_SOURCE`, linking `pond` and `ponctl` against `GLIBC_2.38` symbols (`__isoc23_strtoul`, `__isoc23_sscanf`), which fail on Debian 12 `bookworm` (`glibc 2.36`) with exit status `1` and restart loops | Replaced `_GNU_SOURCE` with `_POSIX_C_SOURCE 200809L` + `_DEFAULT_SOURCE` in `pond.c`, `hal_linux_xpon.c`, and `pkt_sock.c`, and switched `pond.c` from `ppoll`/`accept4` to `pselect` + `accept`/`fcntl` (max `GLIBC_2.34`). Added build-time `verify_max_glibc_version()` (`GLIBC <= 2.36`) in `tools/dros_build/packages_deb.py` with regression tests |
| 2 | Gate 4 (`bookworm`) | Debian 12 `zram-tools` defaults to `ALGO=lz4` in `/usr/sbin/zramswap`, whereas the DROS kernel enables only `CONFIG_ZRAM_BACKEND_ZSTD=y` (`CONFIG_ZRAM_DEF_COMP="zstd"`), causing `zramswap.service` to fail | Added `features/router-core/rootfs/etc/default/zramswap` (`ALGO=zstd`, `PERCENT=50`, `PRIORITY=100`) overlaid by `router-core`, with a regression assertion |

---

## 8. Follow-Up Items

1. **Pending real hardware**: Flash `out/dros-bookworm-6.18-fiberhome_hg5382a.itb` onto physical FiberHome `HG5382A` (`pbs05/uboot-an758x`) and verify `pond@line0.service` optical frontend discovery and OMCI/OAM interop, `router-buttons.service` physical Reset hold and LED feedback, `hwmon` thermal sensors, `fit-sysupgrade` rollback, and `factory` NVMEM calibration reads. See [07-flashing-and-operations.md](07-flashing-and-operations.md).
2. **Remaining matrix builds**: This round verified `bookworm` × `fiberhome_hg5382a` end-to-end across Gates 1–4; the remaining 2 matrix targets (`fiberhome_hg5585f-ct` and `fiberhome_hg5585f-cu` × `bookworm`) can reuse the exact same kernel and pure-C11 userspace `.deb` packages.
