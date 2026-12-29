# 06. DROS End-to-End Acceptance Report (Pure-C11 Zero-Rust & Internalized Dependencies)

> **Language / 语言**：[简体中文](../06-acceptance-report.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

> **Date**: 2026-12-29
> **Verdict**: **All 4 end-to-end acceptance gates (Gates 1–4) passed 100%** (dependency internalization, complete Rust/Cargo removal, pure ISO C11 generic PON service `pon-userspace 0.4.0-1`, `fiberhome_hg5382a` Debian 13 `trixie` FIT `.itb` rebuild, and live QEMU `aarch64` `nandsim` verification).
> **Kernel baseline**: Linux `6.18.71-dros-an7581` (`arm64`, 294 three-layer zero-fuzz patches; single kernel `.deb` shared across `bookworm` and `trixie`).
> **Evidence log**: `build/verify/qemu-trixie-hg5382a-c11/qemu-console.log` (earlier superseded M1 `6.18.67` 6-image logs remain under `build/verify/qemu-trixie-hg5382a/` and `build/verify/qemu-bookworm-hg5585f-ct/`).

---

## 1. Summary

| Gate | Scope | Status | Key Metrics |
| :--- | :--- | :---: | :--- |
| **Gate 1** | Host C11 ASan/UBSan, `validate`, `ruff`, `pytest`, `shellcheck -s sh`, 3-layer Zero-Fuzz patch check, stale-term & Markdown audits | **PASS** | `test_core_hal` + `test_proto` 0 warnings/errors; `validate` OK; `ruff` 0 errors; `pytest` **48/48** passed; **9/9** `sh` scripts 0 warnings; **294/294** patches 0 fuzz 0 offset; 16 Markdown files 0 link/anchor/`$` issues |
| **Gate 2** | Physical removal of cached `pbs05` sources & `.cargo-*`; cross-rebuild without `/opt/cargo/bin` | **PASS** | `cargo`/`rustc` absent from `PATH`; `airoha-pon-modules` 4 `.ko`s rebuilt; hardened MT7916 RV32 verified different from stock; `pon-userspace` `.deb` **67,246 B** (~**77%** smaller than legacy Rust `.deb`), `pond` **198,648 B**, `ponctl` **67,576 B**, linked only to `libm.so.6`/`libc.so.6` |
| **Gate 3** | `fiberhome_hg5382a` (`trixie`, `6.18`) FIT `.itb` rebuild, dual memory gates, `4096 B` alignment, and SquashFS audit | **PASS** | `.itb` **54,599,680 B (52.07 MiB)** `≤ 58 MiB` (**5.93 MiB** headroom); uncompressed `Image` **18,035,200 B (17.20 MiB)** `≤ 36 MiB`; 4 KiB-aligned `/images/rootfs`; `pond`/`ponctl`/`pondctl`/`pon.conf`/`pond@.service` + 4 PON `.ko`s present; zero Python or forbidden paths |
| **Gate 4** | Live `dros_build verify qemu` (`aarch64` `nandsim`) boot, exit code `78` check, atomic upgrade & rollback | **PASS** | `PID 1 = systemd`; full-disk `rootfs_data` auto-resize (`1480 -> 959 LEBs`, `avail_eraseblocks = 521`); sole failed unit `pond@line0.service` (`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`); `ponctl`/`pondctl` & `POND_EXIT=78` OK; `fit-sysupgrade` (`424 LEBs`), double `--rollback`, `reconcile_upper_version` OK; `-EBUSY = 0`; stale mounts = 0 |

---

## 2. Upstream Baselines & Three-Layer Patch Queue (Zero-Fuzz)

| Component | Path / Source | Version / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.71` | `build/sources/linux-6.18.71.tar.xz` | Upstream `kernel.org` LTS baseline (`6.18` stream) |
| `openwrt/openwrt` | `upstreams.lock.yaml` (direct) | `40216cca3332c8b60d73af2645280007caf796a6` |
| `openwrt/mt76` | `build/sources/airoha-mt76` | `467ae2e3f190` (pinned in `upstreams.lock.yaml`) |
| `linux-firmware` | `build/sources/linux-firmware/` | `20261224` (`airoha/en7581_npu_{data,rv32}.bin`, etc.) |
| `airoha-pon-modules` | Internalized `packages/airoha-pon-modules/` | `GPL-2.0-only` (see `packages/airoha-pon-modules/ORIGIN.md`) |
| `airoha-npu-firmware` blobs | Internalized `packages/airoha-npu-firmware/blobs/` | `data`: `11013d49...b0e3a`; stock `rv32`: `d74aa2f8...08af` |
| `pon-userspace` | Internalized pure ISO C11 `packages/pon-userspace/` | `0.4.0-1` (no Rust/Cargo, no external crypto libraries) |

Three-layer patch queue (`targets/airoha/an7581/patches/6.18/`) verified via `dros_build upstream verify-patches --target airoha/an7581 --kernel-stream 6.18 --kernel-tree "$KDIR"` against a clean `build/sources/linux-6.18.71.tar.xz` baseline:

- Result: **`OK: verified 294 patches cleanly (zero fuzz, zero offset)`**
- `00-mainline-backports`: **79** patches (**44** `openwrt/openwrt` + **35** `dros/airoha-pon`)
- `10-openwrt-bsp`: **213** patches (**153** `openwrt/openwrt` + **60** `dros/airoha-pon`)
- `20-custom`: **2** patches (`001-arm64-dts-airoha-build-fiberhome-dtbs.patch`, `002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`)

Device trees (`targets/airoha/an7581/dts/`): 37 `.dts`/`.dtsi` files total — **31** internalized entries in `internalized-dts.txt` and **6** byte-identical to `openwrt/openwrt`.

---

## 3. Gate 1: Host C11 ASan/UBSan, Static Checks, Patches & Docs Audits

- `make -C packages/pon-userspace clean test-asan` (`-std=gnu11 -Wall -Wextra -Werror -Wformat-security -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g`): **0 warnings, 0 ASan/UBSan errors**; `test_core_hal: all tests passed`, `test_proto: all tests passed`.
- `PYTHONPATH=tools python3 -m dros_build validate` → `OK: validated DROS repository at /home/antigravity/eslizn/dros`.
- `ruff check tools` → `All checks passed!` (re-verified after the Gate 4 `qemu_verify.py` fix).
- `PYTHONPATH=tools pytest -v tools/tests` → **47/47** initial pass; **`48 passed in 7.64s`** after adding `test_qemu_failed_units_policy`.
- `shellcheck -s sh` → **9/9 scripts passed with 0 warnings**:
  1. `packages/initramfs-overlay-ubi/hooks/overlay-ubi`
  2. `packages/initramfs-overlay-ubi/scripts/dros-ubi`
  3. `packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi`
  4. `packages/initramfs-overlay-ubi/sbin/apt-restore-packages`
  5. `packages/fit-ubi-upgrade/sbin/fit-sysupgrade`
  6. `features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook`
  7. `tools/hw-probe/extract-voip-hw.sh`
  8. `docker/entrypoint.sh`
  9. `tools/docker-build.sh`
- Stale-term `rg` audit: outside `ORIGIN.md`, `build/`, `out/`, this report, and negative assertions, `packages/pon-userspace/src/{core,proto,cmd}`, `etc/`, and `systemd/` contain zero `OWRT`/`OpenWrt`/`AN7581`/`ProtectKernelTunables`/legacy daemon names. Only historical provenance comments remain in `packages/airoha-mt76-modules/patches/0104..0116` and `targets/airoha/an7581/kconfig/base.config:3` (non-blocking).
- Markdown audit across 16 files (`README*.md` and other `docs/**/*.md`, with GFM anchor slugification and blockquote code-fence handling): **0 broken links, 0 missing anchors, 0 accidental unescaped `$` math pairs**.

---

## 4. Gate 2: Physical Zero-`pbs05` & Zero-Rust Cross-Build Verification

Before rebuilding, `build/sources/{openwrt-pon-drivers,openwrt-pon-userspace,ponwrt-firmware}`, `build/.cargo-git`, `build/.cargo-registry`, `build/kernel/oot/airoha-pon-modules`, and the legacy driver/MT7916/userspace `.deb`s were physically deleted. Rebuilds ran with `PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin` (confirming `cargo` and `rustc` absent from `PATH`).

### 4.1 Kernel & DTB Artifacts (`build/kernel/artifacts/`)

| File | Bytes | MiB | SHA256 | Gate |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `18,035,200` | `17.20` | `51be616c544e948ba5b306f36980ca3f1afba21065f62b57b3579540762045f2` | `≤ 36 MiB` (`37,748,736` B) PASS |
| `Image.gz` | `7,231,315` | `6.90` | `b15878c7144e9817318e8d668707384f2eb39cf565d17cdf60fd9a4e78daf408` | gzip kernel |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `FiberHome HG5585F CU` |

### 4.2 `.deb` Package Inventory (`build/debs/`)

| File | Bytes | SHA256 | Notes |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb` | `9,232,088` | `505622b38086ffb1f2ac5cd7658a5d4a9e59eabdb8acf7b9389bfd0074d31aca` | Shared across `bookworm` & `trixie` |
| `airoha-pon-modules_6.18.71-1_arm64.deb` | `48,424` | `ba6f67aa9a83f7f84f4228dc39b774e11a362d9ef2235891eea16ffbeca8fdcc` | Rebuilt from `packages/airoha-pon-modules/` (4 `.ko`s + `A60993.elf.{pm,dm}`) |
| `airoha-mt76-modules_6.18.71-1_arm64.deb` | `123,300` | `d85b1e42c05e1ad87a21330a1f9c3717285325b7ff27b8f37059aa6137e9f02c` | Built from direct `openwrt/mt76` |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,924` | `6fab082424136d7e61b84b3dbd2987284f2c9e79a39419173018dd5941383fcb` | Rebuilt (`rv32`: `6e7b9cb9...`, `data`: `0e742e7b...`) |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,864` | `ce474f18d9a9f2bbb6cb010b5ad3c583b92ae96efec8b33eef6be59177634d70` | Rebuilt from internalized `blobs/` with 3-pass RV32 hardening |
| `pon-userspace_0.4.0-1_arm64.deb` | `67,246` | `3ebe70f3c3295ff2d16ef5ad413123a795e70c2cf02e6693de660a6230fb4b65` | Pure C11 zero-Rust package; `depends: []` |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `6,336` | `2dbd8f9c2e355b0fc9c4dab2780d705822c823907542295c74429f4c7bc67a27` | `PREREQ="udev"`, strips `hwdb.bin`, full-disk `rootfs_data` auto-resize |
| `fit-ubi-upgrade_0.1.0_all.deb` | `3,486` | `97f2a7c44c0711fb0292c3c322455ba7f4b9c6f89efa550077a84c5ab635ab28` | Atomic `ubirename` swap and `--rollback` |

### 4.3 Internalized MT7916 NPU RV32 Hardening Check

- `en7581_MT7916_npu_data.bin` (`2,940` B): `11013d492120f406586413bad2689305f2713da2f0ebdde21feaf03fc93b0e3a`
- `en7581_MT7916_npu_rv32.bin` stock (`98,260` B): `d74aa2f81214fda24725529a6000bb05c22c2da6f40dfd63f0c20ef067db08af`
  - Pass 1: `ca43154ae531139f20dd320757b6e757eb7e4df312531d345721d84a4b817b34`
  - Pass 2: `1647724e5886faec6aae0dd721fc537043900e8cd54a0edab032cd91abc52426`
  - Pass 3 hardened output (`258,208` B): `c2ac0920cf8ba5cf9a3168335ab0557d04cf83afc5090b40afaff207c3140339` (**diff verified vs stock**)

### 4.4 Pure-C11 `pon-userspace` ELF & `qemu-aarch64-static` Checks

Extracted from `pon-userspace_0.4.0-1_arm64.deb` and inspected with `aarch64-linux-gnu-readelf -h -d`:

| Binary | Bytes | ELF Type | `NEEDED` Libraries |
| :--- | ---: | :--- | :--- |
| `/usr/sbin/pond` | `198,648` | `ELF64`, `DYN (PIE)`, `AArch64` (stripped) | `libm.so.6`, `libc.so.6`, `ld-linux-aarch64.so.1` |
| `/usr/sbin/ponctl` | `67,576` | `ELF64`, `DYN (PIE)`, `AArch64` (stripped) | `libm.so.6`, `libc.so.6`, `ld-linux-aarch64.so.1` |
| `/usr/bin/pondctl` | symlink | `-> ../sbin/ponctl` | Multicall `pondctl` entrypoint |

`qemu-aarch64-static -L /usr/aarch64-linux-gnu` passed for `pond --version` (`pond 0.4.0`), `pond --help`, `ponctl --version` (`ponctl 0.4.0`), `ponctl --help`, and the `pondctl` symlink `--help`.

---

## 5. Gate 3: FIT `.itb` Rebuild & SquashFS Audit

### 5.1 Image Layout & SHA256 (`out/dros-trixie-6.18-fiberhome_hg5382a.itb`)

| Component | Offset / Params | Bytes / MiB | SHA256 | Gate |
| :--- | :--- | ---: | :--- | :--- |
| Full `.itb` | `load/entry = 0x8c000000` | `54,599,680` (`52.07 MiB`) | `cb8c38064e6ce68c81cd6fe0eec4f774b93135f63ae491774f4eb4773ca5b8e4` | `≤ 58.00 MiB` (**`5.93 MiB`** headroom) PASS |
| `/images/kernel-1` (`gzip`) | compressed | `7,231,315` (`6.90 MiB`) | `b15878c7144e9817318e8d668707384f2eb39cf565d17cdf60fd9a4e78daf408` | raw `Image` `18,035,200` B (`17.20 MiB ≤ 36 MiB`) PASS |
| `/images/fdt-1` | `pos = 7,237,632` | `21,493` (`0.02 MiB`) | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a` PASS |
| `/images/ramdisk-1` | `pos = 7,262,208` | `6,312,996` (`6.02 MiB`) | `2aaa022d42e903890636d48de5d1fa51ff45db333a35acf032c9fed540f20d71` | `hwdb.bin=0`, `udevadm=2`, real `losetup` (`199,120 B`) PASS |
| `/images/rootfs` | `pos = 13,578,240` (`mod 4096 = 0`) | `41,021,440` (`39.12 MiB`) | `cdc2fc7b3d115566223e9ef13eb31e3adfd53abca2a387d3936c8147aee58479` | 4096 B aligned PASS |

> *Size delta*: Compared to the earlier `6.18.67` Rust `hg5382a` build (`55,611,392 B` / `53.04 MiB`, `4.96 MiB` headroom), switching to pure C11 saved ~**0.97 MiB** net even with the newer `6.18.71` kernel, widening headroom to **`5.93 MiB`**.

### 5.2 SquashFS `unsquashfs -ll` Audit (5,613 lines)

- **Required entries present**: `/usr/sbin/pond` (`198,648 B`), `/usr/sbin/ponctl` (`67,576 B`), `/usr/bin/pondctl -> ../sbin/ponctl`, `/etc/pon/pon.conf` (`0640`), `/usr/lib/systemd/system/pond@.service` (usr-merged Debian `trixie`, `/lib -> usr/lib`), `/etc/systemd/system/multi-user.target.wants/pond@line0.service -> /usr/lib/systemd/system/pond@.service`, `/etc/systemd/network/10-pon0-gdm2.link`, `/etc/systemd/network/20-pon0.network`, `/etc/nftables.d/10-pon0.nft`, 4 `airoha-pon-modules` `.ko`s, `A60993.elf.{pm,dm}`, `en7581_npu_*`, `/etc/image-id`, and `/usr/sbin/fit-sysupgrade`.
- **Per-board split verified**: wired `hg5382a` contains zero MT7916 firmware, zero `mt7915e.ko`, and zero `hostapd`.
- **Forbidden entries absent**: zero `/usr/bin/python3`, `/usr/lib/python3`, `/etc/dros/`, `/etc/config/`, `/etc/board.json`, `/etc/airoha-pon/`, legacy `airoha-pond`/`airoha-ponctl`/`pon-line-init`, leftover `/boot/{vmlinuz,initrd.img}-*`, or APT `.deb` caches (`/etc/dros-root-only` is the legitimate root-login policy marker).

---

## 6. Gate 4: Live QEMU `aarch64` + `nandsim` Verification

Command:

```bash
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --work-dir build/verify/qemu-trixie-hg5382a-c11 \
  --json
```

| Check | Status | Measured Value |
| :--- | :---: | :--- |
| `pid1` | PASS | `systemd` |
| `overlay_mount` | PASS | SquashFS + UBIFS `compr=zstd` |
| `simulate_uboot_full_data` | PASS | Full-disk `rootfs_data` auto-resized `1480 -> 959 LEBs` (`182.1 -> 118.0 MiB`) |
| `avail_eraseblocks` | PASS | **`521`** (`64.1 MiB`, `>= 500`) |
| `services` | PASS | `systemd-networkd`/`ssh`/`nftables`/`dnsmasq` `active`; UDP/53 listening; IPv4/IPv6 forwarding `= 1`; `NFT_DRYRUN_PASS` |
| `failed_units` / `pond_boot_unit` | PASS | `["pond@line0.service"]` / `failed:ex_config_78_no_restart` (`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`) |
| `dns` | PASS | Loopback `127.0.0.1:53` A query returned `127.0.0.1` |
| `pon_tools` | PASS | `PON_SVC_ENABLED=enabled`, `POND_OK`, `PONCTL_OK`, `PONDCTL_LINK_OK`, `POND_EXIT=78` |
| `apt_hold` | PASS | `initramfs-overlay-ubi` `Pin-Priority: -1` |
| `fit_sysupgrade` | PASS | `fit.new` `424 LEBs` (`52.1 MiB`), `SYSUPGRADE_RC=0`, `APT_BACKUP=yes` |
| `rollback_roundtrip` | PASS | `RB1_RC=0` → `v1`, `RB2_RC=0` → `v2` |
| `reconcile_upper_version` | PASS | Config preserved, `STALE_PURGED=yes`, `APT_PRESERVED=yes` |
| UBI `-EBUSY` / stale mounts | PASS | **0** / **0** |

Console excerpt (`build/verify/qemu-trixie-hg5382a-c11/qemu-console.log`):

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

## 7. Defect Discovered & Fixed in This Round

| # | Gate | Root Cause | Fix |
| :---: | :--- | :--- | :--- |
| 1 | Gate 4 | On hardware-less QEMU `virt`, `pond@line0.service` waits `dev_wait_timeout` and cleanly exits `78` (`EX_CONFIG`). `RestartPreventExitStatus=78` prevents restart loops, yet systemd still marks the unit `failed`, causing `qemu_verify.py`'s prior `FAILED_UNITS=0` check to fail | Kept `pond@.service` free of `SuccessExitStatus=78` (so real hardware still surfaces broken config/missing drivers in `systemctl --failed`) and added `_evaluate_failed_units()` in `tools/dros_build/qemu_verify.py` allowing `FAILED_UNITS=1` only when the sole failed unit is `pond@line0.service` with `ExecMainStatus=78`, `Result=exit-code`, and `NRestarts=0` (covered by `test_qemu_failed_units_policy`) |

> *Historical context*: The 10 earlier M1 `6.18.67` infrastructure fixes (`/images/kernel-1` compatibility, `hwdb.bin` stripping, real `util-linux` `losetup`, full-disk `rootfs_data` auto-resize, `udevadm settle` against UBI `-EBUSY`, etc.) remain in place and passed re-verification in this round.

---

## 8. Follow-Up Items

1. **Pending real hardware**: Verify `pond@line0.service` optical frontend discovery, Stage-1 mode/SN setup and epoch bounce, OMCI/OAM interop, `fit-sysupgrade` rollback, and `factory` NVMEM calibration reads on physical FiberHome `HG5382A` / `HG5585F-CT` / `HG5585F-CU` (`pbs05/uboot-an758x`). See [07-flashing-and-operations.md](07-flashing-and-operations.md).
2. **Optional full-matrix rebuild**: This round verified `trixie` × `fiberhome_hg5382a` end-to-end across Gates 1–4; the remaining 5 matrix targets (`hg5585f-ct/cu` × `trixie`/`bookworm`, `hg5382a` × `bookworm`) can reuse the same kernel `.deb` and `pon-userspace_0.4.0-1_arm64.deb`.
