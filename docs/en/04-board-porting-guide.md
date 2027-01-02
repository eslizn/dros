# 04. Board Porting Guide & FiberHome Variant Specs

> **Language / 语言**：[简体中文](../04-board-porting-guide.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. `board.yaml` Schema & Inheritance (`dros.io/v1alpha1`)

Adding a board requires **zero pipeline code changes**: place a `board.yaml` under `boards/<vendor>/<model>/` and register it in `matrix.yaml`. Profiles support recursive `inherits:` from a shared base profile (e.g. `hg5585f-common.yaml` → `hg5585f-ct` / `hg5585f-cu`):

- **Mappings (`dict`)**: Deep-merged recursively (child overrides parent).
- **Scalars (`str`/`int`/`bool`)**: Child overrides parent.
- **Lists (`list`)**: `capabilities` are deduplicated and merged, with `!<cap>` prefix support to drop an inherited capability. Hardware topology lists (`lan_ports`, `dt_overlays`) are replaced wholesale when specified by the child.

### Example (Variant Profile Using `inherits:`)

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

Standalone profiles (such as `boards/fiberhome/hg5382a/board.yaml`) also declare `vendor`, `model`, `target` (`family`/`subtarget`/`arch`), `boot.format` (`fit-ubi-external-rootfs`), `boot.kernel_loadaddr`, `boot.max_fit_size_mib: 58`, `boot.max_uncompressed_kernel_mib: 36`, `boot.flash` (`type: parallel-nand`, `size_mib: 256`, `peb_size_kib: 128`, `page_size_bytes: 2048`), and `nvmem` cell offsets.

---

## 2. Plug-and-Play Capability Modules (`features/`)

List the desired modules under `capabilities:`; the build system merges their Kconfig fragments, `.deb` packages, native `/etc` templates, and mutual-exclusion rules automatically:

| Feature ID | Default | Purpose | Key Packages / Kconfig |
| :--- | :---: | :--- | :--- |
| `router-core` | Per-board | Native Debian router base (networking, firewall, PPPoE, DHCPv4/RA, `dnsmasq-base` DNS forwarder, UBI Overlay boot & upgrade) | `nftables`, `ppp`, `dnsmasq-base`, `initramfs-overlay-ubi`, `fit-ubi-upgrade`, `CONFIG_WIREGUARD=m` |
| `pon-core` | Auto-required | Vendor-neutral pure-C11 PON userspace stack (`/etc/pon/pon.conf`, enables `pond@line0.service`, `20-pon0.network`, `10-pon0.nft`) | `pon-userspace` (`pond` + `ponctl`) |
| `pon-airoha-xpon` | Per-board | Airoha AN7581 xPON hardware adapter (`requires: [pon-core]`, internalized GPL-2.0 kmods + `10-pon0-gdm2.link`) | `airoha-pon-modules` |
| `pon-frontend-paged-bosa` | Per-board | GN28L95 / UX3363 paged BOSA optical frontend support | Shipped inside `airoha-pon-modules` |
| `offload-airoha-ppe` | Per-board | Airoha NPU PPE wired offload & `gdm1` conduit policy (auto-replaced when Wi-Fi WED firmware is active) | `airoha-en7581-npu-firmware` |
| `phy-maxlinear-gpy211` | Per-board | MaxLinear GPY211C external 2.5GbE PHY (`gdm4` → `lan1`) | `CONFIG_MAXLINEAR_GPHY=y` |
| `wifi-mt7916-wed` | Per-board | MediaTek MT7916D Wi-Fi 6 AP (with dual-band `hostapd` templates) and AN7581 NPU WED hardware offload | `hostapd`, `iw`, `wireless-regdb`, `airoha-mt76-modules`, `airoha-en7581-mt7916-npu-firmware` |
| `usb3-storage` | Per-board | USB 3.0 host controller, removable storage (`FAT`/`exFAT`/`NTFS3`), and USB Ethernet / 4G-5G tethering backup WAN | `CONFIG_USB_XHCI_MTK=m`, `CONFIG_USB_STORAGE=m`, `CONFIG_NTFS3_FS=m`, `CONFIG_USB_RTL8152=m`, `CONFIG_USB_NET_CDC_NCM=m`, `CONFIG_USB_NET_RNDIS_HOST=m` |
| `voip-fxs-pcm` | No (optional) | Optional VoIP FXS/PCM stack (AN7581 ASoC PCM module + `baresip-core`) | `baresip-core`, `alsa-utils`, `CONFIG_SND_SOC=m` |

> **Automatic dependency expansion**: `dros_build.loader` expands `FeatureSpec.requires` via topological DFS when resolving `capabilities:` (placing prerequisites before dependents with deduplication, and raising `ValueError` on missing features or cycles). Declaring `pon-airoha-xpon` alone automatically resolves to `pon-core -> pon-airoha-xpon`.

---

## 3. Phase 1 FiberHome Hardware Comparison

| Attribute | `fiberhome_hg5382a` | `fiberhome_hg5585f-ct` | `fiberhome_hg5585f-cu` |
| :--- | :--- | :--- | :--- |
| **SoC / RAM / Flash** | AN7581 / 512M DDR4 / 256M PNAND | AN7581 / 512M DDR4 / 256M PNAND | AN7581 / 512M DDR4 / 256M PNAND |
| **DTB** | `an7581-fiberhome-hg5382a.dtb` | `an7581-fiberhome-hg5585f-ct.dtb` | `an7581-fiberhome-hg5585f-cu.dtb` |
| **`kernel_loadaddr`** | **`0x8c000000`** | **`0x8a000000`** | **`0x8a000000`** |
| **2.5GbE port (`lan1`)** | External `gdm4` + `GPY211C` (MDIO 7, GPIO34 reset) | External `gdm4` + `GPY211C` (MDIO 7, GPIO34 reset) | **None** (maps to internal 1G `gsw_port1`) |
| **Gigabit switch ports** | `lan2..4` → `gsw_port2..4` | `lan2..4` → `gsw_port2..4` | `lan1..4` → `gsw_port1..4` |
| **Wi-Fi 6** | None | MT7916D (PCIe0+PCIe1, WED offload) | MT7916D (PCIe0+PCIe1, WED offload) |
| **USB** | None | USB 3.0 (`usb0`) + USB 2.0 (`usb1`) | USB 3.0 (`usb0`) + USB 2.0 (`usb1`) |
| **NPU firmware** | `airoha-en7581-npu-firmware` | `airoha-en7581-mt7916-npu-firmware` | `airoha-en7581-mt7916-npu-firmware` |
| **Out-of-tree kmods** | `airoha-pon-modules` | `airoha-pon-modules` + `airoha-mt76-modules` | `airoha-pon-modules` + `airoha-mt76-modules` |
| **EIP-93 crypto engine** | **Disabled** (avoids DMA priority inversion) | **Disabled** (avoids DMA priority inversion) | **Disabled** (avoids DMA priority inversion) |

### Hardware Notes
1. **NAND chip warning**: Some `HG5382A` units ship with Winbond `W29N02KVSIAF` Parallel NAND. Confirm flash ID compatibility with your `pbs05/uboot-an758x` BL2/U-Boot build via stock Telnet/backup before flashing.
2. **NPU firmware mutual exclusion**: `offload-airoha-ppe` provides `airoha-en7581-npu-firmware` by default; enabling `wifi-mt7916-wed` automatically replaces it with `airoha-en7581-mt7916-npu-firmware` (enforced both in YAML resolution and via `Provides/Conflicts: airoha-npu-firmware`).

---

## 4. `factory` UBI Volume NVMEM Layout

FiberHome AN7581 boards share a 1 MiB `ubi:factory` volume (stock dumps must first be converted using `pbs05/fiberhome-factory`):

| Offset | Size | NVMEM Cell | Purpose |
| :--- | :--- | :--- | :--- |
| `0x0000` | `0x0800` (2 KiB) | `pon_calibration` | Factory optical transceiver (GN/UX BOSA) calibration blob |
| `0x1000` | `0x1000` (4 KiB) | `wifi_eeprom` | MT7916D dual-band RF calibration EEPROM (`HG5585F` only) |
| `0x2000` | `0x0006` (6 B) | `fiberhome_base_mac` | Base MAC address (shared by `gdm1/2/4` on `HG5382A`; offset-allocated via `mac-base` on `HG5585F`) |
| `0x2010` | `0x0008` (8 B) | `fiberhome_pon_serial` | Decoded 8-byte ONU PON serial (4-byte vendor ID + 4-byte serial) |
| `0x2020` | `0x0020` (32 B) | `fiberhome_device_serial` | Fixed-length NUL-terminated product serial |

> **FHS note**: DROS does not generate OpenWrt's `/etc/board.json`. MAC addresses, optical calibration, and MT7916 EEPROM are consumed directly by the kernel via DT `nvmem-cells`. Override PON serial/LOID in userspace by editing the standard INI file `/etc/pon/pon.conf`.

---

## 5. New Device Onboarding SOP

### Case A: Adding Another `AN7581` Board (e.g. `HG5585F-USB-SFP` or `ZN504XG-D`)
1. Confirm the matching `.dts` exists in `targets/airoha/an7581/dts/` (shared DTS files sync from `openwrt/openwrt` via `upstream sync-openwrt`; internalized DTS files are listed in `dts/internalized-dts.txt`).
2. Create `boards/<vendor>/<model>/board.yaml` (prefer `inherits:` from a shared base profile), filling in `kind: Board`, `kernel_loadaddr`, `dtb`, `flash`, `nvmem`, and `lan_ports`.
3. Select the exact `capabilities:` for the hardware (omit `wifi-mt7916-wed` on wired-only boards; use `!<cap>` to drop inherited features if needed).
4. Register the board ID in `matrix.yaml`, then validate, build, and run QEMU acceptance:
   ```bash
   PYTHONPATH=tools python3 -m dros_build validate
   PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
   PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite bookworm --kernel-stream 6.18
   PYTHONPATH=tools python3 -m dros_build verify qemu --image out/dros-bookworm-6.18-<new_board_id>.itb --kernel build/kernel/artifacts/Image --json
   ```

### Case B: Bringing Up a Non-Airoha PON SoC Family (e.g. `AN7583`, `RTL9617C`)
1. Create `target.yaml`, `kconfig/base.config`, `dts/`, and `patches/<kver>/{00-mainline-backports,10-openwrt-bsp,20-custom}/` under `targets/<soc>/<subtarget>/`.
2. Register the platform's official upstream repositories in `upstreams.lock.yaml`.
3. **Implement a `struct pon_hal_ops` backend**: Do not fork the OMCI/OAM protocol stacks or `pond`/`ponctl`. Add `packages/pon-userspace/src/hal/hal_<soc>.c` implementing `pon_hal_ops_t` from `packages/pon-userspace/src/include/pon/hal.h`:
   - **Lifecycle & identity**: `open`, `close`, `read_hw_identity` (populate `active_serial`, `dt_model`, `chipset_id`, and `os_version` for 3-tier defaults).
   - **Mode & registration**: `get_mode`, `set_mode`, `set_identity`, `get_identity_text`.
   - **Datapath & security**: `read_datapath`, `apply_datapath` (return `0` on success, `-EAGAIN` while waiting for Alloc-ID, or negative `errno`), `clear_datapath`, `install_omci_msk`, `set_service_ready`.
   - **Status reporting**: `format_status` (human or JSON DOM/registration output).
   - Register the driver name in `src/hal/hal_registry.c` (matching `driver = <name>` in `/etc/pon/pon.conf`) and add the source file to `Makefile`.
4. Add a platform feature (e.g. `features/pon-rtl9617c/feature.yaml`) with `requires: [pon-core]`, bundling the SoC's kernel modules and `.link` naming rule, then onboard boards via Case A.
