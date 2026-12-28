# Bifrost OS

> **Language / 语言**：[简体中文](README.md) | **English**

**An upstream-faithful, minimalist Debian (`arm64`) operating system for xPON fiber routers and ONUs.**

Bifrost OS builds on official Debian (Debian 12 `bookworm` and Debian 13 `trixie`), preserving full `glibc`, `systemd` (PID 1), `apt`/`dpkg`, standard `initramfs-tools`, and `openssh-server` inside a power-cut-safe `49–55 MiB` single FIT (`.itb`) image. It delivers native xPON access, hardware flow offloading, atomic live upgrades with instant rollback, and seamless compatibility with [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x).

---

## Key Capabilities

- **Authentic Debian Experience**: Zero proprietary config directories (no `/etc/bifrost/`, `/etc/config/`, or `/etc/board.json`). Every subsystem uses standard Debian `/etc` paths, online `apt install` works out of the box, and the target image ships zero Python.
- **10G xPON ONU Stack**: Supports `XG-PON`, `XGS-PON`, and `10G-EPON` via `airoha-pond` (OMCI/OAM daemon) and `ponctl`, reads factory optical calibration natively through kernel NVMEM, and lets you configure SN / Registration ID / LOID in `/etc/pon/pon.conf`.
- **Wire-Speed Hardware Offload**: `nftables` `flowtable` (`flags offload`) drives Airoha NPU PPE (wired) and MT7916 Wi-Fi 6 WED (wireless, via `pbs05/mt76`). Wired and wireless NPU firmware packages are strictly separated per board.
- **Flash-Friendly & Atomic Upgrades**: Read-only SquashFS (XZ ARM BCJ) + writable UBIFS (`zstd`) OverlayFS with volatile RAM logs and `zram` minimize NAND wear. First boot automatically reserves a `64 MiB` staging area on U-Boot's full-disk empty volume, enabling live atomic `fit-sysupgrade`, one-command `fit-sysupgrade --rollback`, cross-version config preservation, and `apt-restore-packages`.
- **Multi-Suite Matrix & Automated Verification**: Shares one LTS kernel `.deb` across `bookworm` and `trixie`, tracks upstream patches with a three-layer zero-fuzz queue, and verifies images end-to-end via `verify qemu` (256 MiB NAND simulation). Declarative profiles make onboarding new boards straightforward.

---

## Supported Devices

| Board ID | Model | SoC / RAM / Flash | Wired Ports | Wi-Fi / USB | xPON | Measured `.itb` (`≤ 58 MiB`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | None | Yes | Bookworm `49.0 MiB` / Trixie `53.0 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | Yes | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | Yes | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |

> Always back up stock flash and the `factory` partition before flashing. See [Flashing, Daily Operations & Rollback Guide](docs/en/07-flashing-and-operations.md).

---

## Onboarding New Devices

Bifrost composes declarative YAML layers: **`targets/` (SoC BSP) + `features/` (plug-and-play capabilities) + `boards/` (board profiles)**. Adding a board on an existing SoC requires **zero pipeline code changes**.

### Plug-and-Play Capability Modules (`features/`)

| Feature ID | Description |
| :--- | :--- |
| `router-core` | Core Debian router stack (`systemd-networkd`, `nftables`, `ppp`, `dnsmasq-base`, `initramfs-overlay-ubi`, `fit-sysupgrade`) |
| `pon-airoha-xpon` | Airoha AN7581 xPON MAC driver and Rust OMCI/OAM daemon (`/etc/pon/pon.conf`) |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 paged BOSA optical frontend support |
| `offload-airoha-ppe` | Airoha NPU PPE wired hardware flow offload (automatically replaced with MT7916 firmware when Wi-Fi WED is enabled) |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C external 2.5GbE PHY (`gdm4` → `lan1`) |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP (`hostapd` + `pbs05/mt76`) with NPU WED hardware offload |
| `usb3-storage` | USB 3.0 host controller and removable storage support |
| `voip-fxs-pcm` | Optional (disabled by default) VoIP FXS/PCM stack (AN7581 ASoC PCM module + `baresip-core`) |

### 4 Steps to Add a Board on an Existing SoC

1. **Sync the DTS**: Ensure `<board>.dts` is present under `targets/<family>/<subtarget>/dts/` (e.g. synced from `pbs05/ponwrt` and added to the DTS build list).
2. **Create `board.yaml`**: Add `boards/<vendor>/<model>/board.yaml` (using `inherits:` to reuse a shared base profile, as shown by `fiberhome_hg5585f-ct`):

   ```yaml
   apiVersion: bifrost.io/v1alpha1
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
   PYTHONPATH=tools python3 -m bifrost_build validate
   PYTHONPATH=tools python3 -m bifrost_build board show <new_board_id>
   ```

4. **Build and verify in QEMU**:

   ```bash
   PYTHONPATH=tools python3 -m bifrost_build build image --board <new_board_id> --suite trixie --kernel-stream 6.18
   PYTHONPATH=tools python3 -m bifrost_build verify qemu \
     --image out/bifrost-trixie-6.18-<new_board_id>.itb \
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
| Interface naming / L2 / L3 / VLAN | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| Firewall & hardware offload | `nftables` | `/etc/nftables.conf` |
| PPPoE dialing | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DHCPv4 / DNS | `dnsmasq-base` | `/etc/dnsmasq.conf`, `/etc/dnsmasq.d/` |
| Wi-Fi 6 AP (HG5585F only) | `hostapd` | `/etc/hostapd/hostapd.conf` |
| xPON line config (OMCI / OAM) | `airoha-pond` + `ponctl` | `/etc/pon/pon.conf` |
| Upgrade preserve whitelist | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP SIP endpoint (optional) | `baresip-core` | `/etc/baresip/` |

### Building & Verifying from Source

```bash
# Validate repository config, resolved boards, and build matrix
PYTHONPATH=tools python3 -m bifrost_build validate
PYTHONPATH=tools python3 -m bifrost_build board list
PYTHONPATH=tools python3 -m bifrost_build matrix list --json

# Build kernel, userspace .debs, and a target FIT .itb image
PYTHONPATH=tools python3 -m bifrost_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m bifrost_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m bifrost_build build image --board fiberhome_hg5382a --suite trixie --kernel-stream 6.18

# Run end-to-end QEMU verification (256 MiB NAND sim + auto-resize + upgrade/rollback/reconcile)
PYTHONPATH=tools python3 -m bifrost_build verify qemu \
  --image out/bifrost-trixie-6.18-fiberhome_hg5382a.itb \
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

Upstream BSP, driver, and bootloader contracts draw on [pbs05/ponwrt](https://github.com/pbs05/ponwrt), [pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers), [pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace), [pbs05/mt76](https://github.com/pbs05/mt76), and [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x).

This project is intended for technical research and open-source firmware development. Flashing ONU firmware or modifying optical/PON identity parameters can brick your device, erase unique calibration data, or prevent OLT registration. Always back up your full stock flash and `factory` partition first, and comply with local regulations and ISP policies.
