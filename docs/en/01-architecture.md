# 01. Layered Architecture & Native Debian Control Plane

> **Language / 语言**：[简体中文](../01-architecture.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. Design Goals & Core Constraints

DROS (Debian-based Router Operating System) targets ARM64 routers with integrated xPON ONUs and Gigabit/2.5GbE switches (Phase 1 covers FiberHome `HG5382A`, `HG5585F-CT`, and `HG5585F-CU`). Its goal is to deliver small footprint, wire-speed forwarding, power-cut safety, and maintainable upstream tracking **without altering the core Debian experience**.

### 1.1 Five Architectural Invariants

1. **Authentic Debian userland (`arm64`)**: Preserves full `glibc`, `systemd` (PID 1), `apt`/`dpkg`, standard `initramfs-tools`, and `openssh-server`.
2. **Zero proprietary config directories or config wrappers**: Never introduces `/etc/dros/` or OpenWrt-style `/etc/config/` or `/etc/board.json`. Every subsystem reads standard Debian FHS config files directly, with no Netplan-style abstraction layer.
3. **Zero Python on target & single-purpose tools**: Host/CI orchestration (`tools/`) uses Python 3.12; target images contain only pure POSIX `sh` scripts, `systemd` units, and upstream Rust binaries (`airoha-pond`/`ponctl`), with no monolithic management CLI.
4. **Mainline-only FIT SquashFS mount**: Uses mainline `CONFIG_MTD_UBI_BLOCK=y` and `loop` offset mapping, completely eliminating the out-of-tree OpenWrt `fitblk.c` kernel patch.
5. **100% compatible with the `pbs05/uboot-an758x` boot contract**: Produces single-file FIT (`.itb`) images interchangeable with `uboot-an758x` Web Recovery and `ubiupdatevol`, strictly protecting `bl2`, `fip`, `ubootenv*`, and `factory`.

---

## 2. Four-Layer Orthogonal Model

To scale cleanly from `Airoha AN7581` to future platforms such as `AN7583`, `Realtek RTL9617C`, or other ARM64 routers, repository configuration is split into four orthogonal layers:

```text
+---------------------------------------------------------------------------------+
| Layer 4: Debian Suite (suites/)                                                 |
|   - common/: APT no-recommends, compressed indexes, dpkg nodoc, kernel holds,   |
|              volatile journald                                                  |
|   - trixie/ (Debian 13), bookworm/ (Debian 12): mirrors, package maps, quirks   |
+---------------------------------------------------------------------------------+
| Layer 3: Feature Capabilities (features/)                                       |
|   - router-core, pon-airoha-xpon, pon-frontend-paged-bosa, offload-airoha-ppe   |
|   - phy-maxlinear-gpy211, wifi-mt7916-wed, usb3-storage, voip-fxs-pcm           |
|   - Each Feature bundles: Kconfig fragment + .deb list + conflicts + /etc files |
+---------------------------------------------------------------------------------+
| Layer 2: Board Profiles (boards/)                                               |
|   - Pure YAML with recursive inherits (e.g. hg5585f-common -> ct / cu)          |
|   - Declares LoadAddr, DTB, flash geometry, NVMEM factory cells, ports, caps    |
+---------------------------------------------------------------------------------+
| Layer 1: Target / SoC BSP (targets/)                                            |
|   - airoha/an7581: base Kconfig, DTS (dts/), multi-kernel 3-layer patch queues  |
+---------------------------------------------------------------------------------+
```

**Assembly strategy (Per-Board Rootfs)**:
- Kernel and out-of-tree modules (`linux-image-*.deb`, `airoha-pon-modules-*.deb`, `airoha-mt76-modules-*.deb`) compile once per `Target × Kernel Stream` and are reused across `bookworm` and `trixie`.
- Root filesystems are assembled independently per **`Board × Suite`**: for example, `HG5382A` omits `hostapd`, `mt76`, and the USB stack for minimal footprint.
- NPU firmware packages enforce mutual exclusion via `Provides/Conflicts: airoha-npu-firmware` so wired-only boards never boot with MT7916 WED firmware.

---

## 3. Boot Chain: Standard Debian `initramfs-tools` + Mainline `ubiblock`

`uboot-an758x` Web Recovery (`net/lwip/httpd.c`) writes an uploaded `.itb` to a staging `fit.new` UBI volume, atomically renames it to `fit`, executes ``ubi read $loadaddr fit && bootm $loadaddr`` on boot, and ensures a dynamic `rootfs_data` volume exists (consuming all remaining free space on initial creation).

DROS reuses this contract verbatim while replacing OpenWrt's out-of-tree `fitblk` driver with standard Debian `initramfs-tools`:

```text
BootROM -> BL2 (mtd0) -> BL31 + uboot-an758x (ubi:fip)
  │
  ├── bootcmd: ubi part ubi && ubi read 0x90000000 fit && iminfo && bootm
  ▼
Linux Kernel (Image.gz + board .dtb)
  │ Built-in: CONFIG_MTD_NAND_ECC_SW/HW, CONFIG_MTD_UBI=y, CONFIG_MTD_UBI_BLOCK=y,
  │           CONFIG_BLK_DEV_LOOP=y, CONFIG_SQUASHFS_XZ=y, CONFIG_UBIFS_FS_ZSTD=y,
  │           CONFIG_OVERLAY_FS=y
  ▼
Debian initramfs.cpio.xz (/init -> scripts/local-bottom/overlay-ubi)
  │ 1. Resolve the "fit" volume ID on ubi0 and run ubiblock --create -> /dev/ubiblock0_<vol>
  │ 2. dd the first 256 KiB FIT header to /run/fit.hdr
  │ 3. Parse /images/rootfs data-position and data-size (4096 B aligned) via fdtget
  │ 4. losetup -r -o "$OFFSET" --sizelimit "$SIZE" onto /dev/loop0 and mount SquashFS ro
  │ 5. Mount ubi0:rootfs_data (UBIFS, compr=zstd) at /run/overlay; if free LEBs < 64 MiB
  │    and the volume is empty (mainline fs/ubifs/sb.c auto-formatted U-Boot full-disk
  │    volume) or carries .factory-reset, unmount and recreate rootfs_data reserving
  │    64 MiB for live atomic fit-sysupgrade staging (with udevadm settle + retries)
  │ 6. Compare /etc/image-id vs upper/.base-image-id (safe cross-version reconciliation; see 02)
  │ 7. Handle factory-reset flag (/run/overlay/.factory-reset) if requested
  │ 8. Mount overlayfs (lowerdir=/run/rom, upperdir=/run/overlay/upper, workdir=/run/overlay/work) on ${rootmnt}
  ▼
Debian run-init -> /sbin/init (/lib/systemd/systemd, PID 1)
```

> **Why drop the `fitblk` patch?** `fitblk.c` is an OpenWrt-specific out-of-tree block driver. Because DROS keeps standard Debian `initramfs-tools`, combining mainline `ubiblock` + `fdtget` + `losetup -r -o` achieves the same zero-copy read-only mount with zero kernel patches and zero maintenance burden when tracking newer LTS kernels.

> **Live upgrade and rollback**: `fit-sysupgrade` writes the new image into a temporary `fit.new` volume and executes `ubirename /dev/ubi0 fit fit.old fit.new fit` under `udevadm settle` + retry protection. If anything goes wrong, `fit-sysupgrade --rollback` validates the `fit.old` header and atomically swaps `fit` and `fit.old` back.

---

## 4. Native Debian FHS Control Plane

### 4.1 Subsystem & FHS Path Mapping

| Domain | Software | Standard Path | Design Notes |
| :--- | :--- | :--- | :--- |
| Fixed interface naming | `systemd-udevd` + DSA | `/etc/systemd/network/10-*.link` | `lan2..4` named by DTS `label`; `lan1` (`gdm4`) and `pon0` (`gdm2`) bound via `.link` driver path |
| Bridge / IP / VLAN / DHCPv6-PD | `systemd-networkd` | `/etc/systemd/network/*.{netdev,network}` | `br-lan` sets `MACAddressPolicy=none` to match hardware switch MAC |
| PPPoE dialing | `ppp` (`pppd`) | `/etc/ppp/peers/provider` | Uses standard `pon`/`poff` and `systemd` units |
| Firewall & offload | `nftables` | `/etc/nftables.conf` | `flowtable` with `flags offload` drives Airoha NPU PPE and MT7916 WED |
| LAN DHCPv4 / DNS | `dnsmasq-base` | `/etc/dnsmasq.conf`, `/etc/dnsmasq.d/` | `systemd-resolved` is excluded to avoid port 53 conflicts |
| Wi-Fi 6 AP (HG5585F) | `hostapd` | `/etc/hostapd/hostapd.conf` | Uses `pbs05/mt76` with `wed_enable=Y npu_enable=1` |
| xPON control agent | `airoha-pond` + `ponctl` | `/etc/pon/pon.conf` | Small 5-line `--config` patch replaces OpenWrt's `/etc/config/pon` |
| Upgrade whitelist | `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` | Extra paths preserved across firmware upgrades |
| SSH management | `openssh-server` | `/etc/ssh/sshd_config.d/` | Full SFTP and modern public-key authentication |
| VoIP (optional) | `baresip-core` | `/etc/baresip/` | Pairs with the `an7581-pcm` ALSA sound card |

### 4.2 Data Path & Hardware Offload Loop

```text
[Fiber PON] ──> pon0 (gdm2) ──> pon0.<VLAN> ──> ppp0 (pppd)
                  │                                │
                  ▼                                ▼
         Airoha NPU (PPE Flowtable + MT7916 WED) <── nftables flowtable (flags offload)
                  ▲                                ▲
                  │                                │
         br-lan (MACAddressPolicy=none) <── lan1 (2.5G gdm4) + lan2..4 (DSA) + wlan0/wlan1
```

---

## 5. Five Runtime Pitfalls & Hardening Measures

### 5.1 Two-Stage PON Startup Sequence
Upstream `airoha-pond` handles OMCI/OAM frames only; it does not set the kernel optical mode or program the PLOAM serial number. `airoha-pond@.service` therefore runs in two strict stages:
1. `ExecStartPre=/usr/libexec/pon-line-init %i`: reads the line section from `/etc/pon/pon.conf` and executes:
   - `ponctl --device <pon_dev> mode set <mode>`
   - `ponctl --device <pon_dev> identity set --serial <sn> --registration-id <regid>`
   - `ip link set <omci0|oam0> up`
2. `ExecStart=/usr/sbin/airoha-pond --config /etc/pon/pon.conf --line %i`

### 5.2 Protecting Native `br-lan` MAC (Preventing PPE Offload Failure)
On `HG5382A`, `gdm1`, `gdm4` (`lan1`), and `gdm2` (`pon0`) share the base MAC from `factory` NVMEM. `systemd-networkd` defaults to `MACAddressPolicy=persistent` (synthesizing a hash MAC from `machine-id`), which breaks Airoha PPE L2/L3 flowtable matching. `20-br-lan.netdev` enforces:

```ini
[NetDev]
Name=br-lan
Kind=bridge
MACAddressPolicy=none
```

### 5.3 Dynamic Wireless Flowtable Enrollment (Avoiding Boot-Order Failure)
Linux `nf_flow_table` requires every interface in `devices = { ... }` to exist when rules load. At boot time, `nftables.service` runs before `hostapd` creates `wlan0`/`wlan1`, so listing them statically breaks the entire ruleset:
- `/etc/nftables.conf` statically declares only wired interfaces: `devices = { pon0, lan1, lan2, lan3, lan4 };`.
- The `wifi-mt7916-wed` feature ships `/usr/libexec/nft-flowtable-wlan-hook`, invoked by `hostapd` `ExecStartPost=`, which dynamically adds `wlan0`/`wlan1` into the hardware flowtable.

### 5.4 Reliability on Battery-less (No-RTC) Devices
- **Clock continuity**: Ships Debian `fake-hwclock` plus `systemd-timesyncd` so cold boots do not reset to 1970 and break HTTPS APT certificate validation.
- **Hardware watchdog**: Configures `RuntimeWatchdogSec=30s` in `/etc/systemd/system.conf.d/00-watchdog.conf` for unattended recovery.
- **No port 53 conflict**: Excludes `systemd-resolved` so `dnsmasq` owns UDP/TCP 53 cleanly.

### 5.5 Headless First-Boot Network & SSH Security Policy
- **Default LAN**: `br-lan` is configured as `192.168.1.1/24` with `systemd-networkd`'s built-in `DHCPServer=yes` so devices are reachable immediately after flashing without a serial cable.
- **SSH provisioning**:
  - When `SSH_AUTHORIZED_KEYS` is supplied at build time, keys are installed into `admin`'s `authorized_keys` and password auth is disabled via `/etc/ssh/sshd_config.d/10-dros-auth.conf`.
  - Without injected keys, `admin` defaults to password `dros` with `chage -d 0`, forcing a password change on first SSH or console login.
