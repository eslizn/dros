# DROS

> **Language / 语言**：[简体中文](README.md) | **English**

**DROS (Debian-based Router Operating System) — an upstream-faithful, minimalist Debian (`arm64`) operating system for xPON fiber routers and ONUs.**

DROS builds on official Debian (Debian 12 `bookworm` and Debian 13 `trixie`), preserving full `glibc`, `systemd` (PID 1), `apt`/`dpkg`, standard `initramfs-tools`, and `openssh-server` inside a power-cut-safe `49–55 MiB` single FIT (`.itb`) image. It delivers native xPON access, hardware flow offloading, atomic live upgrades with instant rollback, and seamless compatibility with [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x).

> **First login:** Prefer injecting `SSH_AUTHORIZED_KEYS`. Otherwise use an isolated direct LAN connection: `ssh -tt root@192.168.1.1`, empty initial password, immediate password change. Anyone on the LAN can race to claim first login.

---

## Key Capabilities

- **Authentic Debian Experience**: Zero proprietary config directories (no `/etc/dros/`, `/etc/config/`, or `/etc/board.json`). Every subsystem uses standard Debian `/etc` paths, online `apt install` works out of the box, and the target image ships zero Python.
- **10G xPON ONU Stack**: Conditionally packaged and auto-enabled per board via `pon-airoha-xpon` (`airoha-pond` OMCI/OAM daemon + `ponctl`), supporting `XG-PON`, `XGS-PON`, and `10G-EPON` with native kernel NVMEM optical calibration and customizable SN / Registration ID / LOID in `/etc/airoha-pon/pon.conf` (zero PON coupling on pure-Ethernet boards).
- **Wire-Speed Hardware Offload**: `nftables` `flowtable` (`flags offload`) drives Airoha NPU PPE (wired) and MT7916 Wi-Fi 6 WED (wireless, via official `openwrt/mt76` + local patch queue). Wired and wireless NPU firmware packages are strictly separated per board.
- **Flash-Friendly & Atomic Upgrades**: Read-only SquashFS (XZ ARM BCJ) + writable UBIFS (`zstd`) OverlayFS with volatile RAM logs and `zram` minimize NAND wear. First boot automatically reserves a `64 MiB` staging area on U-Boot's full-disk empty volume, enabling live atomic `fit-sysupgrade`, one-command `fit-sysupgrade --rollback`, cross-version config preservation, and `apt-restore-packages`.
- **Multi-Suite Matrix & Automated Verification**: Tracks the **latest active Linux LTS (`longterm`)** by default (automatically ignoring non-LTS `stable`/`mainline` releases, while remaining adjustable via `upstreams.lock.yaml` or CLI); shares one LTS kernel `.deb` across `bookworm` and `trixie`, with a three-layer zero-fuzz patch queue and automated `verify qemu` (256 MiB NAND simulation).

---

## Supported Devices

| Board ID | Model | SoC / RAM / Flash | Wired Ports | Wi-Fi / USB | xPON | Measured `.itb` (`≤ 58 MiB`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | None | Yes | Bookworm `49.1 MiB` / Trixie `53.2 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | Yes | Bookworm `50.8 MiB` / Trixie `54.9 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | Yes | Bookworm `50.8 MiB` / Trixie `54.9 MiB` |

> Always back up stock flash and the `factory` partition before flashing. See [Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md).

---

## Upstream Dependencies & Locked Versions

All non-APT upstream repositories, source tarballs, and firmware blobs are pinned in [upstreams.lock.yaml](upstreams.lock.yaml) (Debian suites are declared under `suites/*/suite.yaml`):

| Upstream ID | Source / Branch | Locked Version / Commit | Role |
| :--- | :--- | :--- | :--- |
| `linux-6.18` | [kernel.org `linux-6.18.y`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git) (`longterm`) | `6.18.71` | Primary LTS kernel baseline (`latest-lts` policy by default; ignores non-LTS `stable`/`mainline`; `linux-next-lts` slot reserved) |
| `Debian` | [deb.debian.org](https://deb.debian.org/debian) / `security.debian.org` (`arm64`) | Debian 13 `trixie` (Stable) / Debian 12 `bookworm` (LTS) | Authentic `glibc` + `systemd` + `apt`/`dpkg` userland base (`stable-and-lts`) |
| `openwrt` | [openwrt/openwrt](https://github.com/openwrt/openwrt) (`main`) | `40216cca3332` (`2026-12-28`) | Direct upstream for generic 6.18 backports and base AN7581 SoC patches/DTS (`164` shared patches + `27` shared DTS; reference only) |
| `ponwrt` | [pbs05/ponwrt](https://github.com/pbs05/ponwrt) (`master`) | `c2dec6dfb812` (`2026-12-22`) | PON/FiberHome overlay on top of `openwrt/openwrt` (`54` patches + `25` ONU DTS synced on demand via `sync-ponwrt`; regular builds fetch only the 2 SHA256-verified MT7916 NPU blobs, and the 3 hardening scripts live under `packages/airoha-npu-firmware/tools/`) |
| `openwrt-pon-drivers` | [pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers) (`main`) | `bea1486fc63c` (`2026-12-19`) | First-party out-of-tree kernel modules: `airoha-xpon` and `airoha-pon-frontends` (`paged-bosa` / `en7572`) |
| `openwrt-pon-userspace` | [pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace) (`main`) | `c5c145a5dd55` (`2026-12-19`) | First-party Rust OMCI/OAM daemon `airoha-pond` (`0.3.0`) and CLI `ponctl` (`0.2.0`) with a local 5-line `--config` patch |
| `airoha-mt76` | [openwrt/mt76](https://github.com/openwrt/mt76) (`master`) | `467ae2e3f190` (`2026-10-08`) | Direct official `openwrt/mt76` + `18` local patches under `packages/airoha-mt76-modules/patches/` (`17` AN7581 MT7916 NPU/WED patches + Linux 6.18 `mac80211` compat patch) |
| `linux-firmware` | [kernel.org `linux-firmware.git`](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git) (`release-tag`) | `20261224` / `6569e83cfaab` (`2026-12-24`) | Tracked by official `YYYYMMDD` release tags: EN7581 NPU base firmware and MT7916 blobs (per-file SHA256 verified) |
| `uboot-an758x` | [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) (`main`) | `4686fb7f71d7` (`2026-12-19`) | Bootloader and UBI layout contract reference (`64 MiB` `$loadaddr` / `$verifyaddr` verification window; not built) |

> External one-time stock migration tools (`fiberhome-factory`, `an758x-stock2ubi`) are not build dependencies and are documented in [07. Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md). Run `PYTHONPATH=tools python3 -m dros_build upstream status` to inspect locks, or `upstream check` to probe `kernel.org` and upstream remotes. See [03. 2D Build Matrix & Upstream Patch Pipeline](docs/en/03-upstream-and-patches.md) to adjust tracking policy.

---

## Onboarding New Devices

DROS composes declarative YAML layers: **`targets/` (SoC BSP) + `features/` (plug-and-play capabilities) + `boards/` (board profiles)**. Adding a board on an existing SoC requires **zero pipeline code changes**.

### Plug-and-Play Capability Modules (`features/`)

| Feature ID | Description |
| :--- | :--- |
| `router-core` | Core Debian router stack (`systemd-networkd`, `nftables`, `ppp`, `dnsmasq-base` DNS forwarder, `WireGuard` kmod, `initramfs-overlay-ubi`, `fit-sysupgrade`) |
| `pon-airoha-xpon` | Airoha AN7581 xPON MAC driver and Rust OMCI/OAM daemon (`/etc/airoha-pon/pon.conf`, auto-enables `airoha-pond@line0` per board) |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 paged BOSA optical frontend support |
| `offload-airoha-ppe` | Airoha NPU PPE wired hardware flow offload & `gdm1` DSA conduit policy (automatically replaced with MT7916 firmware when Wi-Fi WED is enabled) |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C external 2.5GbE PHY (`gdm4` → `lan1`) |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP (`hostapd` dual-band templates + `openwrt/mt76`) with NPU WED hardware offload |
| `usb3-storage` | USB 3.0 host controller, removable storage (`ext4` / `FAT32` / `exFAT` / `NTFS3`), and USB Ethernet / 4G-5G tethering backup WAN support |
| `voip-fxs-pcm` | Optional (disabled by default) VoIP FXS/PCM stack (AN7581 ASoC PCM module + `baresip-core`) |

### 4 Steps to Add a Board on an Existing SoC

1. **Sync the DTS**: Ensure `<board>.dts` is present under `targets/<family>/<subtarget>/dts/` (e.g. synced from `pbs05/ponwrt` and added to the DTS build list).
2. **Create `board.yaml`**: Add `boards/<vendor>/<model>/board.yaml` (using `inherits:` to reuse a shared base profile, as shown by `fiberhome_hg5585f-ct`):

   ```yaml
   apiVersion: dros.io/v1alpha1
   kind: Board
   id: fiberhome_hg5585f-ct
   variant: CT
   inherits: boards/fiberhome/hg5585f-common.yaml

   boot:
     dtb: an7581-fiberhome-hg5585f-ct.dtb

   network:
     lan_ports:
       - { netdev: lan1, speed: 2500, phy: maxlinear_gpy211c, bus: gdm4, mdio_addr: 7 }
       - { netdev: lan2, speed: 1000, switch_port: gsw_port2 }
       - { netdev: lan3, speed: 1000, switch_port: gsw_port3 }
       - { netdev: lan4, speed: 1000, switch_port: gsw_port4 }

   capabilities:
     - phy-maxlinear-gpy211
   ```

3. **Register and validate**: Add the board ID to `matrix.yaml`, then validate:

   ```bash
   PYTHONPATH=tools python3 -m dros_build validate
   PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
   ```

4. **Build and verify in QEMU**:

   ```bash
   PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite trixie --kernel-stream 6.18
   PYTHONPATH=tools python3 -m dros_build verify qemu \
     --image out/dros-trixie-6.18-<new_board_id>.itb \
     --kernel build/kernel/artifacts/Image \
     --json
   ```

> **Bringing up a new SoC platform** (e.g. `AN7583`, `RTL9617C`): add `target.yaml`, `kconfig/base.config`, `dts/`, and patch queues under `targets/<family>/<subtarget>/`, register its upstream sources in `upstreams.lock.yaml`, then follow the same 4 steps above. Full specification: [04. Board Porting Guide](docs/en/04-board-porting-guide.md).

---

## Quick Start

### Flashing & Everyday Configuration

- **Flashing & ops**: See [07. Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md) for stock backups, `factory` conversion, `uboot-an758x` Web Recovery, live upgrades, and `--rollback`.
- **Standard Debian configuration paths**:

| Domain | Component | Config Path |
| :--- | :--- | :--- |
| Interface naming / L2 / L3 / VLAN / LAN DHCPv4 & RA | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| Firewall & hardware offload | `nftables` | `/etc/nftables.conf`, `/etc/nftables.d/` |
| PPPoE dialing | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DNS cache & forwarder | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`, `/etc/dnsmasq.d/` |
| Wi-Fi 6 AP (HG5585F only, off by default) | `hostapd` (`hostapd@wlan0` / `wlan1`) | `/etc/hostapd/wlan0.conf`, `wlan1.conf` (`.example` templates included) |
| Airoha xPON line config (OMCI / OAM) | `airoha-pond` + `ponctl` | `/etc/airoha-pon/pon.conf` |
| Upgrade preserve whitelist | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP SIP endpoint (optional) | `baresip-core` | `/etc/baresip/` |

### Cross-Platform Build with Docker (Linux / macOS / WSL2)

The repository provides a multi-arch (`linux/amd64` and Apple Silicon / ARM64 `linux/arm64`) [Dockerfile](Dockerfile) and wrapper script [docker-build.sh](tools/docker-build.sh) bundling the cross-compiler toolchain, Rust `stable` (required for `Cargo.lock` v4), `mmdebstrap`, `qemu-user-static` (`binfmt_misc`), and `qemu-system-aarch64`. `--privileged` is used only for `mmdebstrap` `arm64` chroot mounts and `binfmt_misc` registration; the entrypoint automatically restores `out/` ownership back to your host UID:GID on exit:

```bash
# Build all 6 production FIT (.itb) images (auto-builds the builder image on first run)
./tools/docker-build.sh build-all

# Build a single board/suite (set DROS_VERIFY_QEMU=1 to run QEMU verification after build)
DROS_BOARDS=fiberhome_hg5382a DROS_SUITES=trixie ./tools/docker-build.sh build-all

# Run a single step or open an interactive shell inside the container
./tools/docker-build.sh python3 -m dros_build validate
./tools/docker-build.sh /bin/bash
```

Or invoke `docker` directly (for CI or custom runners):

```bash
docker build -t dros-builder:latest .
docker run --rm --privileged \
  -v "$(pwd):/workspace" \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  dros-builder:latest build-all
```

### Building & Verifying from Source (Native Host)

```bash
# Validate repository config, resolved boards, and build matrix
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board list
PYTHONPATH=tools python3 -m dros_build matrix list --json

# Build kernel, userspace .debs, and a target FIT .itb image
PYTHONPATH=tools python3 -m dros_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m dros_build build image --board fiberhome_hg5382a --suite trixie --kernel-stream 6.18

# Run end-to-end QEMU verification (256 MiB NAND sim + auto-resize + upgrade/rollback/reconcile)
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

---

## Detailed Documentation

Browse the full [Docs Index](docs/en/README.md) ([中文文档](docs/README.md)):

- **Getting Started & Ops**: [07. Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md)
- **Porting New Devices**: [04. Board Porting Guide & FiberHome Variant Specs](docs/en/04-board-porting-guide.md)
- **Architecture & Internals**: [01. Layered Architecture & Native Debian Control Plane](docs/en/01-architecture.md) · [02. Storage Layout, Memory Gates & Trimming](docs/en/02-storage-and-trimming.md) · [03. 2D Build Matrix & Upstream Patch Pipeline](docs/en/03-upstream-and-patches.md) · [05. VoIP (FXS/PCM) Technical Roadmap](docs/en/05-voip-fxs-roadmap.md)
- **Verification**: [06. M1 End-to-End Acceptance Report](docs/en/06-acceptance-report.md)

---

## Acknowledgements & Disclaimer

Upstream BSP, driver, and bootloader contracts draw on [openwrt/openwrt](https://github.com/openwrt/openwrt), [openwrt/mt76](https://github.com/openwrt/mt76), [pbs05/ponwrt](https://github.com/pbs05/ponwrt), [pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers), [pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace), [pbs05/mt76](https://github.com/pbs05/mt76), and [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x).

This project is intended for technical research and open-source firmware development. Flashing ONU firmware or modifying optical/PON identity parameters can brick your device, erase unique calibration data, or prevent OLT registration. Always back up your full stock flash and `factory` partition first, and comply with local regulations and ISP policies.
