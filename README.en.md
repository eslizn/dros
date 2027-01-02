<div align="center">

# DROS

**Debian-based Router Operating System**

Upstream-faithful, minimalist Debian (`arm64`) OS for routers and 10G xPON ONUs

[![Debian](https://img.shields.io/badge/Debian-12%20Bookworm-A81D33?style=flat-square&logo=debian&logoColor=white)](suites/)
[![Linux LTS](https://img.shields.io/badge/Linux%20LTS-6.18.71-FCC624?style=flat-square&logo=linux&logoColor=black)](upstreams.lock.yaml)
[![Arch](https://img.shields.io/badge/Arch-ARM64-0091BD?style=flat-square&logo=arm&logoColor=white)](#supported-devices)
[![FIT Image](https://img.shields.io/badge/FIT%20Image-48--51%20MiB%20(%E2%89%A458%20MiB)-2EA44F?style=flat-square)](#supported-devices)
[![Target Python](https://img.shields.io/badge/Target%20Python-Zero-3776AB?style=flat-square)](#key-capabilities)
[![Bootloader](https://img.shields.io/badge/Bootloader-uboot--an758x-555555?style=flat-square)](https://github.com/pbs05/uboot-an758x)

[简体中文](README.md) · **English**

[Key Capabilities](#key-capabilities) · [Supported Devices](#supported-devices) · [Architecture](#architecture-overview) · [Quick Start](#quick-start) · [Onboarding](#onboarding-new-devices) · [Upstreams](#upstream-dependencies--locked-versions) · [Docs](#documentation)

</div>

---

DROS builds on official Debian 12 (`bookworm` LTS), preserving full `glibc`, `systemd` (PID 1), `apt`/`dpkg`, standard `initramfs-tools`, and `openssh-server` inside a power-cut-safe `48–51 MiB` single External-Data FIT (`.itb`) image. It delivers native 10G xPON access, hardware flow offloading, full-payload-verified live upgrades with instant atomic rollback, and seamless compatibility with [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x).

> [!IMPORTANT]
> **First-login security notice:** Prefer injecting `SSH_AUTHORIZED_KEYS` at build time. Otherwise connect over an isolated direct LAN link with `ssh -tt root@192.168.1.1` — the initial `root` password is empty and requires an immediate change on first login. Anyone on the LAN can race to claim first login.

---

## Key Capabilities

| Area | Capabilities & Design Highlights |
| :--- | :--- |
| **Authentic Debian** | Zero proprietary config directories (no `/etc/dros/`, `/etc/config/`, or `/etc/board.json`). Every subsystem uses standard Debian `/etc` paths, online `apt install` works out of the box, and target images ship zero Python. |
| **Generic Pure-C11 10G xPON** | Split into vendor-neutral `pon-core` (pure-C11 `pon-userspace`: `pond` + `ponctl`, `XG-PON` / `XGS-PON` / `10G-EPON`, zero Rust/Cargo) and hardware adapter `pon-airoha-xpon` (`requires: [pon-core]`, internalized GPL-2.0 `airoha-pon-modules`). Uses standard INI `/etc/pon/pon.conf` with 3-tier identity defaults; pure-Ethernet boards stay free of PON coupling. |
| **Wire-Speed Hardware Offload** | `nftables` `flowtable` (`flags offload`) drives Airoha NPU PPE (wired) and MT7916 Wi-Fi 6 WED (wireless, via official `openwrt/mt76` + 18 local patches). Wired and wireless NPU firmware packages are strictly isolated per board to prevent boot crashes. |
| **Flash-Friendly & Atomic Upgrades** | `48–51 MiB` External-Data FIT `.itb` (mainline `ubiblock` + read-only SquashFS XZ ARM BCJ) paired with `UBIFS zstd` OverlayFS, volatile RAM journal, and `zram` to minimize NAND wear. First boot automatically reserves a `64 MiB` staging area, enabling SHA-256 readback-verified `fit-sysupgrade`, one-command `--rollback`, cross-version config preservation, and `apt-restore-packages`. |
| **Out-of-the-Box Routing & Safe Defaults** | `systemd-networkd` manages LAN DHCPv4 and IPv6 RA while `dnsmasq-base` serves DNS-only caching/forwarding on `br-lan` / `lo` port 53 with automatic upstream DNS sync. Ships modular `WireGuard`, USB Ethernet / 4G-5G tethering backup WAN, and `FAT`/`exFAT`/`NTFS3`; Wi-Fi 6 radios stay off by default with dual-band `hostapd` templates. |
| **LTS Kernel Matrix & Automated Verification** | Built on Debian 12 `bookworm`, tracking the **latest active Linux LTS (`longterm`)** by default (automatically ignoring non-LTS `stable`/`mainline` releases), sharing one LTS kernel `.deb` across all boards on the SoC with a 3-layer zero-fuzz patch queue, host ASan/UBSan C11 tests, and automated `verify qemu` (`256 MiB nandsim`). |

---

## Supported Devices

| Board ID | Model | SoC / RAM / Flash | Wired Ports | Wi-Fi 6 / USB 3.0 | xPON | Measured `.itb` (`≤ 58 MiB`) |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | — | ✅ | Bookworm `48.21 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | ✅ MT7916D + USB 3.0 | ✅ | Bookworm `50.73 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 1G | ✅ MT7916D + USB 3.0 | ✅ | Bookworm `50.73 MiB` |

> [!TIP]
> Always back up full stock flash and the `factory` partition before flashing. See [07. Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md) for conversion, `uboot-an758x` Web Recovery, upgrades, and rollbacks.

---

## Architecture Overview

```mermaid
flowchart LR
    T["targets/ (SoC BSP)"] --> B["dros_build pipeline"]
    F["features/ (capability modules)"] --> B
    P["boards/ (board YAML profiles)"] --> B
    S["suites/ (Debian 12 bookworm)"] --> B
    B --> FIT["Single FIT .itb (48-51 MiB): Image.gz + DTB + initramfs + SquashFS"]
    FIT --> Q["verify qemu (256 MiB nandsim)"]
    FIT --> U["uboot-an758x (atomic ubi0:fit swap)"]
```

### Standard Debian FHS Configuration Paths

| Domain | Component | Config Path |
| :--- | :--- | :--- |
| Interface naming / L2 / L3 / VLAN / LAN DHCPv4 & RA | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| Firewall & hardware offload | `nftables` | `/etc/nftables.conf`, `/etc/nftables.d/` |
| PPPoE dialing | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DNS cache & forwarder | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`, `/etc/dnsmasq.d/` |
| Wi-Fi 6 AP (HG5585F only, off by default) | `hostapd` (`hostapd@wlan0` / `wlan1`) | `/etc/hostapd/wlan0.conf`, `wlan1.conf` (`.example` templates included) |
| Generic xPON line config (OMCI / OAM) | `pond` + `ponctl` (`pondctl` symlink) | `/etc/pon/pon.conf` (standard INI) |
| Upgrade preserve whitelist | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP SIP endpoint (optional) | `baresip-core` | `/etc/baresip/` |

---

## Quick Start

### Cross-Platform Build with Docker (Linux / macOS / WSL2)

The repository includes a multi-arch [Dockerfile](Dockerfile) (`linux/amd64` and Apple Silicon `linux/arm64`) and wrapper script [docker-build.sh](tools/docker-build.sh) bundling only the pure-C cross-compiler (`gcc-aarch64-linux-gnu`, **zero Rust/Cargo or `g++` dependencies**), `mmdebstrap`, `qemu-user-static` (`binfmt_misc`), and `qemu-system-aarch64`. `--privileged` is used only for `arm64` chroot mounts and `binfmt_misc` registration; the entrypoint restores `out/` ownership back to your host UID:GID on exit:

```bash
# Build all 3 production FIT (.itb) images (auto-builds the builder image on first run)
./tools/docker-build.sh build-all

# Build a single board/suite (set DROS_VERIFY_QEMU=1 to run QEMU verification after build)
DROS_BOARDS=fiberhome_hg5382a DROS_SUITES=bookworm ./tools/docker-build.sh build-all

# Run a single step or open an interactive shell inside the container
./tools/docker-build.sh python3 -m dros_build validate
./tools/docker-build.sh /bin/bash
```

> [!TIP]
> **macOS (Apple Silicon & Intel) build tip:** Default macOS APFS is case-insensitive, which causes filename collisions when extracting Linux kernel sources and slows down `mmdebstrap` over VirtioFS. Mount `/workspace/build` onto a Linux Docker named volume (`ext4`, case-sensitive with native POSIX permissions) while keeping final artifacts in your local `out/` directory:
>
> ```bash
> docker build -t dros-builder:latest .
> docker run --rm --privileged \
>   -v "$(pwd):/workspace" \
>   -v dros-build-cache:/workspace/build \
>   -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
>   dros-builder:latest build-all
> ```

<details>
<summary><b>Expand: Building & verifying from source on a native Linux host</b></summary>

```bash
# Validate repository config, resolved boards, and build matrix
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board list
PYTHONPATH=tools python3 -m dros_build matrix list --json

# Build kernel, pure-C11 userspace .debs, and a target FIT .itb image
PYTHONPATH=tools python3 -m dros_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m dros_build build image --board fiberhome_hg5382a --suite bookworm --kernel-stream 6.18

# Run host C11 ASan/UBSan tests and end-to-end QEMU verification
make -C packages/pon-userspace test-asan
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

</details>

### Automated Releases (GitHub Releases)

Push a `v*` tag or run [`.github/workflows/release.yml`](.github/workflows/release.yml) manually to execute **Gate 1–4 full-matrix builds and QEMU verification**. CI resolves the live Debian point release and locked Linux LTS kernel version into a composite label (versioned: `v0.1.0-deb12.15-k6.18.71`; untagged: `latest-deb12.15-k6.18.71` under the single rolling `latest` tag), publishing 3 versioned `dros-<version>-<board>.itb` images, `dros-debs-<version>-arm64.tar.gz`, `release-manifest.json`, and `SHA256SUMS`:

```bash
# Preview the composite version label (omit --version for latest-deb<deb>-k<kern>)
PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0
PYTHONPATH=tools python3 -m dros_build release tag

# Push either a full composite tag (verified against upstream) or a short tag (auto-expanded & cleaned up)
git tag v0.1.0 && git push origin v0.1.0

# Assemble and verify release artifacts locally (same logic as CI publish-release)
LABEL="$(PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0)"
PYTHONPATH=tools python3 -m dros_build release prepare \
  --tag "$LABEL" --version-label "$LABEL" --images-dir out \
  --kernel-deb-dir build/debs/kernel \
  --userspace-deb-dir build/debs/userspace \
  --out-dir release-out
(cd release-out && sha256sum -c SHA256SUMS)
```

---

## Onboarding New Devices

DROS composes declarative YAML layers: **`targets/` (SoC BSP) + `features/` (plug-and-play capabilities with topological `requires:` expansion) + `boards/` (board profiles)**. Adding a board on an existing SoC requires **zero pipeline code changes**.

### Plug-and-Play Capability Modules (`features/`)

| Feature ID | Description |
| :--- | :--- |
| `router-core` | Core Debian router stack (`systemd-networkd`, `nftables`, `ppp`, `dnsmasq-base` DNS forwarder, `WireGuard` kmod, `initramfs-overlay-ubi`, `fit-sysupgrade`) |
| `pon-core` | Vendor-neutral pure-C11 PON userspace stack (`pon-userspace`: `pond` + `ponctl`, `/etc/pon/pon.conf`, `pond@line0.service`, `20-pon0.network`, `10-pon0.nft`) |
| `pon-airoha-xpon` | Airoha AN7581 xPON hardware adapter (`requires: [pon-core]`, internalized GPL-2.0 `airoha-pon-modules` + `10-pon0-gdm2.link`) |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 paged BOSA optical frontend support |
| `offload-airoha-ppe` | Airoha NPU PPE wired hardware flow offload & `gdm1` DSA conduit policy (automatically replaced with internalized MT7916 firmware when Wi-Fi WED is enabled) |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C external 2.5GbE PHY (`gdm4` → `lan1`) |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP (`hostapd` dual-band templates + `openwrt/mt76`) with NPU WED hardware offload |
| `usb3-storage` | USB 3.0 host controller, removable storage (`ext4` / `FAT32` / `exFAT` / `NTFS3`), and USB Ethernet / 4G-5G tethering backup WAN support |
| `voip-fxs-pcm` | Optional (disabled by default) VoIP FXS/PCM stack (AN7581 ASoC PCM module + `baresip-core`) |

### 4 Steps to Add a Board on an Existing SoC

1. **Sync the DTS**: Ensure `<board>.dts` is present under `targets/<family>/<subtarget>/dts/` (shared DTS files sync from `openwrt/openwrt` via `upstream sync-openwrt`; internalized DTS files are listed in `dts/internalized-dts.txt`).
2. **Create `board.yaml`**: Add `boards/<vendor>/<model>/board.yaml` (using `inherits:` to reuse a shared base profile).
3. **Register and validate**: Add the board ID to `matrix.yaml`, then run `validate` and `board show <new_board_id>`.
4. **Build and verify in QEMU**: Run `build image` and `verify qemu --json` to pass all automated gates.

<details>
<summary><b>Expand: <code>boards/fiberhome/hg5585f-ct/board.yaml</code> example & validation commands</b></summary>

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

```bash
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite bookworm --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-<new_board_id>.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

</details>

> [!NOTE]
> **Bringing up a new SoC platform** (e.g., `AN7583`, `RTL9617C`): add `target.yaml`, `kconfig/base.config`, `dts/`, and patch queues under `targets/<family>/<subtarget>/`, implement a `struct pon_hal_ops` (`pon_hal_ops_t`) backend under `packages/pon-userspace/src/hal/`, and add a platform feature with `requires: [pon-core]` to reuse the generic `pond` and `ponctl` binaries. Full specification: [04. Board Porting Guide](docs/en/04-board-porting-guide.md).

---

## Upstream Dependencies & Locked Versions

All external upstream repositories, source tarballs, and firmware blobs point directly to official upstreams and are pinned in [upstreams.lock.yaml](upstreams.lock.yaml) (Debian suites are declared under `suites/*/suite.yaml`):

| Upstream ID | Source / Branch | Locked Version / Commit | Role |
| :--- | :--- | :--- | :--- |
| `linux-6.18` | [kernel.org `linux-6.18.y`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git) (`longterm`) | `6.18.71` | Primary LTS kernel baseline (`latest-lts` default; ignores non-LTS `stable`/`mainline`; `linux-next-lts` reserved) |
| `Debian` | [deb.debian.org](https://deb.debian.org/debian) / `security.debian.org` (`arm64`) | Debian 12 `bookworm` | Authentic `glibc` + `systemd` + `apt`/`dpkg` userland base (`lts`) |
| `openwrt` | [openwrt/openwrt](https://github.com/openwrt/openwrt) (`main`) | `40216cca3332` (`2026-12-28`) | Direct upstream for generic 6.18 backports and base AN7581 SoC patches/DTS (`44` generic + `153` Airoha patches, `6` shared DTS) |
| `airoha-mt76` | [openwrt/mt76](https://github.com/openwrt/mt76) (`master`) | `467ae2e3f190` (`2026-10-08`) | Official `openwrt/mt76` + `18` local patches (`17` MT7916 NPU/WED + Linux 6.18 `mac80211` compat) |
| `linux-firmware` | [kernel.org `linux-firmware.git`](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git) (`release-tag`) | `20261224` / `6569e83cfaab` | Tracked by `YYYYMMDD` release tags: EN7581 NPU base and MT7916 firmware (per-file SHA256 verified) |
| `uboot-an758x` | [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) (`main`) | `4686fb7f71d7` (`2026-12-19`) | Bootloader and UBI layout contract reference (`64 MiB` `$loadaddr` / `$verifyaddr` window; not built) |

### Internalized Components (Zero Third-Party Fork Build Dependencies)

PON drivers, MT7916 NPU blobs/tools, and FiberHome/PON kernel patches/DTS live directly in this repository alongside the pure-C11 generic PON userspace stack. Regular builds fetch zero unofficial forks:

| In-Tree Path | License / Origin Tag | Contents |
| :--- | :--- | :--- |
| `packages/pon-userspace/` | ISO C11 (zero Rust/Cargo) | Generic `pond` + `ponctl` (`pondctl` symlink), self-contained AES-128-CMAC, OMCI/OAM stacks, and `pon_hal_ops_t` HAL |
| `packages/airoha-pon-modules/` | `GPL-2.0-only` (see `ORIGIN.md`) | `airoha-pon-frontends` + `airoha-xpon` sources and EN7572 optical firmware `A60993.elf.{pm,dm}` |
| `packages/airoha-npu-firmware/{blobs,tools}/` | SHA-256 locked | Stock MT7916 NPU blobs (`en7581_MT7916_npu_{data,rv32}.bin`) and 3 RV32 TDMA hardening passes |
| `targets/airoha/an7581/` | `X-Upstream-Source: dros/airoha-pon` | `95` PON/FiberHome/AN7581 patches (`00`: `35`, `10`: `60`), `31` internalized DTS (`dts/internalized-dts.txt`), and `2` `20-custom` patches |

> External stock migration tools (`fiberhome-factory`, `an758x-stock2ubi`) are not build dependencies; see [07. Flashing & Operations Guide](docs/en/07-flashing-and-operations.md). Run `PYTHONPATH=tools python3 -m dros_build upstream status` to inspect locks or `upstream check` to probe remotes; see [03. Upstream Patch Pipeline](docs/en/03-upstream-and-patches.md) to adjust tracking policy.

---

## Documentation

Browse the full [Docs Index](docs/en/README.md) ([中文文档](docs/README.md)):

| Category | Document | Coverage |
| :--- | :--- | :--- |
| **Getting Started & Ops** | [07. Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md) | Stock backups, `factory` conversion, Web Recovery, `/etc/pon/pon.conf` & `--rollback` |
| **Porting New Devices** | [04. Board Porting Guide & FiberHome Variant Specs](docs/en/04-board-porting-guide.md) | `board.yaml`, `features/`, `pon_hal_ops_t` & new SoC onboarding SOP |
| **Architecture** | [01. Layered Architecture & Native Debian Control Plane](docs/en/01-architecture.md) | Control plane, pure-C11 generic PON service, data path, hardware offload & hardening |
| **Storage & Trimming** | [02. Storage Layout, Memory Gates & Trimming](docs/en/02-storage-and-trimming.md) | 256M NAND UBI layout, dual memory-window gates & size optimization |
| **Pipeline & Patches** | [03. 2D Build Matrix & Upstream Patch Pipeline](docs/en/03-upstream-and-patches.md) | `latest-lts` policy, direct `openwrt/openwrt` 3-layer zero-fuzz queue & sync tooling |
| **VoIP Roadmap** | [05. VoIP (FXS/PCM) Technical Roadmap](docs/en/05-voip-fxs-roadmap.md) | AN7581 PCM driver, SLIC probing & `baresip-core` integration |
| **Verification** | [06. M1 End-to-End Acceptance Report](docs/en/06-acceptance-report.md) | Production `.itb` sizes, FHS audit & QEMU test matrix |

---

## Acknowledgements & Disclaimer

Upstream BSP, driver, and bootloader contracts draw on [openwrt/openwrt](https://github.com/openwrt/openwrt), [openwrt/mt76](https://github.com/openwrt/mt76), [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x), and prior open-source AN7581 xPON kernel driver and reference work (internalization provenance is recorded in `packages/airoha-pon-modules/ORIGIN.md`).

> [!WARNING]
> This project is intended for technical research and open-source firmware development. Flashing ONU firmware or modifying optical/PON identity parameters can brick your device, erase unique calibration data, or prevent OLT registration. Always back up your full stock flash and `factory` partition first, and comply with local regulations and ISP policies.
