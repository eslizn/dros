# 03. 2D Build Matrix & Upstream Patch Pipeline

> **Language / 语言**：[简体中文](../03-upstream-and-patches.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. 2D Orthogonal Build Matrix (Kernel Decoupled from Suite)

DROS defines its build matrix as **`Kernel Stream × Debian Suite × Board`**, leveraging Linux ABI stability to share compiled kernel artifacts across Debian releases:

```text
                        Debian 13 (trixie)              Debian 12 (bookworm)
                    +-------------------------------+-------------------------------+
Linux 6.18 LTS      | [Tier-1 Enabled]              | [Tier-1 Enabled]              |
(linux-6.18.y)      | Reuses the same 6.18 .deb     | Reuses the same 6.18 .deb     |
                    +-------------------------------+-------------------------------+
Next Annual LTS     | [Tier-2 Slot: enabled=false]  | [Tier-2 Slot: enabled=false]  |
(e.g. linux-7.x.y)  | Enable once released upstream | Reuses the same next-lts .deb |
                    +-------------------------------+-------------------------------+
```

- **Build deduplication**: Today, `6.18` × (`trixie`, `bookworm`) × 3 boards yields **6 firmware images** from just **1** `airoha/an7581 @ 6.18` kernel and out-of-tree driver build. Enabling `next-lts` later builds 12 images from just 2 kernel jobs.
- **Why not backport to Linux 6.12 LTS?** Core AN7581 subsystems (`airoha_npu`, `airoha_ppe` hardware flow offload, `pcs-airoha`, `en7581-nfc` parallel NAND, `an7581-usb-phy`, `an7581-pcm`) landed in `6.15–6.18+`, and `openwrt/mt76` (+ AN7581 NPU/WED patches) relies on newer `mac80211`/`page_pool` APIs. Reverse-backporting tens of thousands of lines to `6.12` carries high risk for little benefit, while both Bookworm and Trixie userlands run cleanly on 6.18+. DROS therefore keeps a **multi-kernel architecture** focused **forward** (`6.18 LTS` + `next-lts` slot).

---

## 2. Upstream Baseline Locking, Tracking Policy & Out-of-Tree `.deb` Packaging

All external repositories are pinned in `upstreams.lock.yaml`, governed by a top-level `tracking_policy` (**default `latest-lts`: follows only the newest active Linux LTS and ignores non-LTS `stable`/`mainline` releases**, while remaining adjustable):

| `tracking_policy.kernel_channel` | Behavior | When to Use |
| :--- | :--- | :--- |
| **`latest-lts` (default)** | Filters `kernel.org/releases.json` strictly to non-EOL `moniker: "longterm"` releases (e.g. skips `7.4` `mainline` / `7.3.11` `stable` and selects `6.18.71`) | Recommended production default |
| `pinned-lts` | Stays on a chosen LTS series (with `target_stream`, e.g. `"6.18"`) | Defer cross-series upgrades during release freeze |
| `stable` | Opt-in override allowing non-LTS `kernel.org` `stable` releases | Testing newer driver features |
| `mainline` | Opt-in override allowing latest mainline releases | Early hardware bring-up |
| `pinned` | Freezes to an exact version (with `target_version`, e.g. `"6.18.67"`) | Reproducing issues or locked builds |

Common commands:
```bash
# Check kernel.org and upstream remotes under current policy (latest-lts by default)
PYTHONPATH=tools python3 -m dros_build upstream check

# Preview another channel temporarily without modifying the lockfile
PYTHONPATH=tools python3 -m dros_build upstream check --channel stable --no-git-remotes

# Adjust tracking policy (add --sync-lock to update version/tarball_url/sha256)
PYTHONPATH=tools python3 -m dros_build upstream configure --channel pinned-lts --stream 6.18
PYTHONPATH=tools python3 -m dros_build upstream configure --channel latest-lts --clear-stream --sync-lock
```

> `validate` enforces that whenever `kernel_channel` is `latest-lts` or `pinned-lts`, every enabled `kernel-base` upstream must declare `channel: longterm`.

| ID | Upstream Source | Role & Artifacts |
| :--- | :--- | :--- |
| `linux-6.18` | `git.kernel.org/.../stable/linux.git` (`linux-6.18.y`, pinned `6.18.71`) | Primary LTS kernel; packaged via `make modules_install INSTALL_MOD_STRIP=1` + `dpkg-deb -Zxz` into `linux-image-*.deb` |
| `linux-next-lts` | `git.kernel.org/.../stable/linux.git` | Reserved slot for the next `kernel.org` `longterm` LTS branch |
| `openwrt` | `openwrt/openwrt` (`main` @ `40216cca3332`) | Direct upstream for generic 6.18 backports and base AN7581 patches/DTS (`44` generic + `153` Airoha patches, `6` shared DTS) |
| `airoha-mt76` | `openwrt/mt76` (`467ae2e3f190`) + 18 local patches | Tracks official `openwrt/mt76` directly with `packages/airoha-mt76-modules/patches/` (17 AN7581 MT7916 NPU/WED patches + Linux 6.18 compat patch) installed under `/lib/modules/<kver>/updates/` |
| `linux-firmware` | `git.kernel.org/.../firmware/linux-firmware.git` (`release-tag`: `20261224`) | Tracked by official `YYYYMMDD` tags; provides SHA256-verified EN7581 NPU base firmware and MT7916 Wi-Fi 6 blobs |
| `uboot-an758x` | `pbs05/uboot-an758x` | Bootloader and UBI layout contract reference (not rebuilt by main pipeline) |

### Internalized Components (Zero Third-Party Fork Build Dependencies)

| In-Tree Path | License / Origin | Role & Artifacts |
| :--- | :--- | :--- |
| `packages/airoha-pon-modules/` | `GPL-2.0-only` (see `ORIGIN.md`) | Internalized `src/airoha-pon-frontends/src`, `src/airoha-xpon/src`, and EN7572 firmware `A60993.elf.{pm,dm}`; built via `build_order` into `airoha-pon-modules-<kver>.deb` |
| `packages/airoha-npu-firmware/{blobs,tools}/` | SHA-256 locked (`package.yaml`) | Internalized `en7581_MT7916_npu_{data,rv32}.bin` and 3 RV32 TDMA hardening passes; SHA-256 verified before hardening |
| `packages/pon-userspace/` | ISO C11 (zero Rust/Cargo) | Pure-C11 `pond` / `ponctl` (`pondctl` symlink), packaged as `pon-userspace_0.4.0-1_arm64.deb` (`/etc/pon/pon.conf`) |
| `targets/airoha/an7581/` | `X-Upstream-Source: dros/airoha-pon` | `95` PON/FiberHome/AN7581 patches (`00`: `35`, `10`: `60`) and `31` internalized DTS (`dts/internalized-dts.txt`) |

> **Symbol dependency**: `airoha-xpon` consumes exported symbols from `airoha-pon-frontends` via `KBUILD_EXTRA_SYMBOLS`, so `build_pon_modules_deb` builds `src/airoha-pon-frontends/src` first and `src/airoha-xpon/src` second according to `build_order`, packaging both into `airoha-pon-modules-<kver>.deb`.

---

## 3. Three-Layer Zero-Fuzz Patch Queue

Each SoC target stores patches per kernel stream (e.g. `targets/airoha/an7581/patches/6.18/`) and applies them strictly in lexicographical order across three layers (`294` total patches today):

```text
targets/airoha/an7581/patches/6.18/
├── 00-mainline-backports/   # 79 patches: 44 openwrt/openwrt + 35 dros/airoha-pon
├── 10-openwrt-bsp/          # 213 patches: 153 openwrt/openwrt + 60 dros/airoha-pon
│                            # (single-dir interleaved sorted order, e.g. 607 -> 608 -> 609)
└── 20-custom/               # 2 patches: minimal DROS patches (fitblk.c excluded)
```

**Provenance & zero-fuzz rule**:
- Official patches carry `X-Upstream-Source: openwrt/openwrt`, `X-Upstream-Commit: <sha>`, and `X-Upstream-Path:`.
- Internalized PON/FiberHome/AN7581 patches carry `X-Upstream-Source: dros/airoha-pon` (counted as valid provenance by `scan_patch_queue`).
- Every patch must pass `git apply --check` and `patch --fuzz=0` cleanly with zero fuzz and zero offset against the target kernel tree.
- Line-number drift is automatically refreshed and re-exported rather than carried forward as dirty patches.

---

## 4. Automated Upstream Tracking & Rebasing (`dros_build.sync`)

1. **Check**: Scheduled weekly via `.github/workflows/upstream-sync.yml` or invoked locally with `python3 -m dros_build upstream check`, comparing `upstreams.lock.yaml` against `kernel.org/releases.json` (filtering to `longterm` by default under `tracking_policy`) and direct upstream remote heads (`openwrt/openwrt`, `openwrt/mt76`, `pbs05/uboot-an758x`).
2. **Direct Sync Preserving Internalized Files (`upstream sync-openwrt`)**: Running `PYTHONPATH=tools python3 -m dros_build upstream sync-openwrt --openwrt-dir <path> --verify-tree <tree>`:
   - Preserves all `31` `.dts`/`.dtsi` files listed in `targets/airoha/an7581/dts/internalized-dts.txt` (never overwritten by `openwrt/openwrt`) while syncing remaining shared DTS files.
   - Preserves every `.patch` in `00-mainline-backports` and `10-openwrt-bsp` whose header carries `X-Upstream-Source: dros/airoha-pon`, merging them with official `openwrt/openwrt` patches in sorted filename order (preserving interleaved sequences such as `607 -> 608 -> 609`) and tagging official patches with `X-Upstream-Source: openwrt/openwrt` and `X-Upstream-Commit: <sha>`.
3. **Isolated Rebase & Deduplication**: Applies `00 -> 10 -> 20` in a clean `git worktree` against a new point release:
   - Patches matching `git apply --reverse --check` (already absorbed upstream) are flagged and pruned.
   - Offset-only patches that merge cleanly are re-exported at zero offset.
   - True semantic conflicts halt immediately at the offending patch with context diffs for manual review (never silently dropped or fuzz-applied).

---

## 5. Four Automated Verification Gates

1. **Gate 1 — C11 ASan/UBSan, config & static checks**:
   ```bash
   make -C packages/pon-userspace test-asan
   PYTHONPATH=tools python3 -m dros_build validate
   ruff check tools
   PYTHONPATH=tools pytest -v tools/tests
   shellcheck -s sh \
     packages/initramfs-overlay-ubi/hooks/overlay-ubi \
     packages/initramfs-overlay-ubi/scripts/dros-ubi \
     packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi \
     packages/initramfs-overlay-ubi/sbin/apt-restore-packages \
     packages/fit-ubi-upgrade/sbin/fit-sysupgrade \
     features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook \
     tools/hw-probe/extract-voip-hw.sh \
     docker/entrypoint.sh \
     tools/docker-build.sh
   ```
2. **Gate 2 — Pure-C zero-Rust kernel, driver, firmware & userspace builds**: Cross-compiles `linux-image-*.deb` (`arm64`), DTBs, internalized `packages/airoha-pon-modules/`, SHA-256-verified `packages/airoha-npu-firmware/blobs/` hardened firmware, `openwrt/mt76`, and pure-C11 `pon-userspace` (no `cargo` or `g++`).
3. **Gate 3 — Package integrity & dual memory gates**: Verifies empty `dpkg --audit`, zero Python, and zero `/etc/airoha-pon` inside `mmdebstrap`, and enforces **`.itb <= 58 MiB`** and **raw `Image <= 36 MiB`** via `verify_image_gates()`.
4. **Gate 4 — Automated QEMU `nandsim` acceptance**: Runs `python3 -m dros_build verify qemu --image <itb> --kernel <Image> --json` (`qemu-system-aarch64` + 256 MiB Parallel NAND simulation, `dros.nandsim_uboot_full_data=1`), validating `PID 1 = systemd`, first-boot `rootfs_data` auto-resize (`avail_eraseblocks >= 500`), `systemd-networkd`/`ssh`/`nftables` + `nft -c`, `pond@line0.service` enabled, `pond`/`ponctl`/`pondctl` `--help` and exit code **`78`** via `PON_DEV_WAIT_TIMEOUT=1 pond ...` without PON hardware, `apt` `-1` pinning, live atomic `fit-sysupgrade`, double `--rollback` (`v2 -> v1 -> v2`), and `reconcile_upper_version`.
