# 03. 2D Build Matrix & Upstream Patch Pipeline

> **Language / 语言**：[简体中文](../03-upstream-and-patches.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. 2D Orthogonal Build Matrix (Kernel Decoupled from Suite)

Bifrost defines its build matrix as **`Kernel Stream × Debian Suite × Board`**, leveraging Linux ABI stability to share compiled kernel artifacts across Debian releases:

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
- **Why not backport to Linux 6.12 LTS?** Core AN7581 subsystems (`airoha_npu`, `airoha_ppe` hardware flow offload, `pcs-airoha`, `en7581-nfc` parallel NAND, `an7581-usb-phy`, `an7581-pcm`) landed in `6.15–6.18+`, and `pbs05/mt76` relies on newer `mac80211`/`page_pool` APIs. Reverse-backporting tens of thousands of lines to `6.12` carries high risk for little benefit, while both Bookworm and Trixie userlands run cleanly on 6.18+. Bifrost therefore keeps a **multi-kernel architecture** focused **forward** (`6.18 LTS` + `next-lts` slot).

---

## 2. Upstream Baseline Locking & Out-of-Tree `.deb` Packaging

All external repositories are pinned in `upstreams.lock.yaml`:

| ID | Upstream Source | Role & Artifacts |
| :--- | :--- | :--- |
| `linux-6.18` | `git.kernel.org/.../stable/linux.git` (`linux-6.18.y`) | Primary LTS kernel; `make bindeb-pkg` produces `linux-image-*.deb` |
| `linux-next-lts` | `git.kernel.org/.../stable/linux.git` | Reserved slot for the next annual LTS kernel |
| `ponwrt` | `pbs05/ponwrt` | Source of `target/linux/airoha/dts`, `patches-6.18`, and MT7916 NPU firmware patches |
| `openwrt-pon-drivers` | `pbs05/openwrt-pon-drivers` | Builds `airoha-pon-modules-<kver>.deb` (`airoha-xpon` + `paged-bosa`/`en7572`) |
| `airoha-mt76` | `pbs05/mt76` | Builds `airoha-mt76-modules-<kver>.deb` installed under `/lib/modules/<kver>/updates/` to override mainline `mt7915e` with AN7581 NPU RX/WED support |
| `openwrt-pon-userspace` | `pbs05/openwrt-pon-userspace` | Cross-compiles Rust `airoha-pond`/`ponctl` with a 5-line `--config` patch reading `/etc/pon/pon.conf` |
| `uboot-an758x` | `pbs05/uboot-an758x` | Bootloader and UBI layout contract reference (not rebuilt by main pipeline) |

> **Symbol dependency**: `airoha-xpon` consumes exported symbols from `airoha-pon-frontends` via `KBUILD_EXTRA_SYMBOLS`, so `airoha-pon-frontends` is built first and packaged together into `airoha-pon-modules-<kver>.deb`.

---

## 3. Three-Layer Zero-Fuzz Patch Queue

Each SoC target stores patches per kernel stream (e.g. `targets/airoha/an7581/patches/6.18/`) and applies them strictly in lexicographical order across three layers:

```text
targets/airoha/an7581/patches/6.18/
├── 00-mainline-backports/   # Stable driver backports from newer mainline (shrinks over time)
├── 10-upstream-ponwrt/      # Synced from pbs05/ponwrt target/linux/airoha/patches-6.18/
│                            # Every patch carries X-Upstream-Commit: <sha> provenance header
└── 20-custom/               # Minimal Bifrost-specific patches (fitblk.c intentionally excluded)
```

**Zero-fuzz rule**:
- Every patch must pass `git apply --check` cleanly with zero fuzz and zero offset against the target kernel tree.
- Line-number drift is automatically refreshed and re-exported rather than carried forward as dirty patches.

---

## 4. Automated Upstream Tracking & Rebasing (`bifrost_build.sync`)

1. **Check**: Scheduled weekly via `.github/workflows/upstream-sync.yml` or invoked locally with `python3 -m bifrost_build upstream status`, comparing `upstreams.lock.yaml` against upstream `kernel.org` and `pbs05/*` heads.
2. **Import & Sanitize**: Pulls AN7581-relevant files from `dts/` and `patches-6.18/` (filtering unrelated SoCs and OpenWrt glue such as `fitblk` / `mtk_bmt`) and stamps `X-Upstream-Commit:` and `X-Upstream-Source:` headers.
3. **Isolated Rebase & Deduplication**: Applies `00 -> 10 -> 20` in a clean `git worktree` against a new point release:
   - Patches matching `git apply --reverse --check` (already absorbed upstream) are flagged and pruned.
   - Offset-only patches that merge cleanly are re-exported at zero offset.
   - True semantic conflicts halt immediately at the offending patch with context diffs for manual review (never silently dropped or fuzz-applied).

---

## 5. Four Automated Verification Gates

1. **Gate 1 — Config & static checks**:
   ```bash
   PYTHONPATH=tools python3 -m bifrost_build validate
   ruff check tools
   PYTHONPATH=tools pytest -v tools/tests
   shellcheck -s sh \
     packages/initramfs-overlay-ubi/hooks/overlay-ubi \
     packages/initramfs-overlay-ubi/scripts/bifrost-ubi \
     packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi \
     packages/initramfs-overlay-ubi/sbin/apt-restore-packages \
     packages/airoha-pon-userspace/libexec/pon-line-init \
     packages/fit-ubi-upgrade/sbin/fit-sysupgrade \
     features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook \
     tools/hw-probe/extract-voip-hw.sh
   ```
2. **Gate 2 — Kernel & driver compilation**: Cross-compiles `linux-image-*.deb` (`arm64`), validates DTBs, and builds out-of-tree `openwrt-pon-drivers` and `pbs05/mt76` modules.
3. **Gate 3 — Package integrity & dual memory gates**: Verifies empty `dpkg --audit` inside `mmdebstrap` and enforces **`.itb <= 58 MiB`** and **raw `Image <= 36 MiB`** via `verify_image_gates()`.
4. **Gate 4 — Automated QEMU `nandsim` acceptance**: Runs `python3 -m bifrost_build verify qemu --image <itb> --kernel <Image> --json` (`qemu-system-aarch64` + 256 MiB Parallel NAND simulation, `bifrost.nandsim_uboot_full_data=1`), validating `PID 1 = systemd`, first-boot `rootfs_data` auto-resize (`avail_eraseblocks >= 500`), `systemd-networkd`/`ssh`/`nftables` + `nft -c`, `airoha-pond`/`ponctl`, `apt` `-1` pinning, live atomic `fit-sysupgrade`, double `--rollback` (`v2 -> v1 -> v2`), and `reconcile_upper_version`.
