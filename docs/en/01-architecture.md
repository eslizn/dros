# 01. Layered Architecture & Native Debian Control Plane

> **Language / 语言**：[简体中文](../01-architecture.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. Design Goals & Core Constraints

DROS (Debian-based Router Operating System) targets ARM64 routers with integrated xPON ONUs and Gigabit/2.5GbE switches (Phase 1 covers FiberHome `HG5382A`, `HG5585F-CT`, and `HG5585F-CU`). Its goal is to deliver small footprint, wire-speed forwarding, power-cut safety, and maintainable upstream tracking **without altering the core Debian experience**.

### 1.1 Five Architectural Invariants

1. **Authentic Debian userland (`arm64`)**: Preserves full `glibc`, `systemd` (PID 1), `apt`/`dpkg`, standard `initramfs-tools`, and `openssh-server`.
2. **Zero proprietary config directories or config wrappers**: Never introduces `/etc/dros/` or OpenWrt-style `/etc/config/` or `/etc/board.json`. Every subsystem reads standard Debian FHS config files directly, with no Netplan-style abstraction layer.
3. **Zero Python on target & single-purpose tools**: Host/CI orchestration (`tools/`) uses Python 3.12; target images contain only pure POSIX `sh` scripts, `systemd` units, and pure ISO C11 binaries (`pond`/`ponctl`, zero Rust/Cargo), with no monolithic management CLI.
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
|   - bookworm/ (Debian 12): mirrors, package maps, quirks                        |
+---------------------------------------------------------------------------------+
| Layer 3: Feature Capabilities (features/)  [topological requires: expansion]    |
|   - router-core, pon-core, pon-airoha-xpon, pon-frontend-paged-bosa             |
|   - offload-airoha-ppe, phy-maxlinear-gpy211, wifi-mt7916-wed, usb3-storage     |
|   - voip-fxs-pcm                                                                |
|   - Each Feature bundles: Kconfig + .deb list + requires/conflicts + /etc files |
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
- Kernel and out-of-tree modules (`linux-image-*.deb`, `airoha-pon-modules-*.deb`, `airoha-mt76-modules-*.deb`) compile once per `Target × Kernel Stream` and are reused across all boards on the SoC (keeping multi-suite extensibility).
- Root filesystems are assembled independently per **`Board × Suite`**: for example, `HG5382A` omits `hostapd`, `mt76`, and the USB stack for minimal footprint.
- NPU firmware packages enforce mutual exclusion via `Provides/Conflicts: airoha-npu-firmware` so wired-only boards never boot with MT7916 WED firmware.

---

## 3. Boot Chain: Standard Debian `initramfs-tools` + Mainline `ubiblock`

`uboot-an758x` Web Recovery (`net/lwip/httpd.c`) removes any existing `rootfs_data` (wiping user data) before staging an uploaded `.itb` into `fit.new` and renaming it to `fit`, executes `ubi read $loadaddr fit && bootm $loadaddr` on boot, and ensures a dynamic `rootfs_data` volume exists (consuming all remaining free space on initial creation).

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
| Fixed interface naming | `systemd-udevd` + DSA | `/etc/systemd/network/1*.link` | `lan2..4` named by DTS `label`; `gdm1` (`offload-airoha-ppe`), `pon0` (`pon-airoha-xpon`), and `lan1` (`phy-maxlinear-gpy211`) matched per feature via `OF_FULLNAME`, `wlan*` via `Type=wlan`, all with `MACAddressPolicy=none` |
| Bridge / IP / VLAN / LAN DHCPv4 & RA / PD | `systemd-networkd` | `/etc/systemd/network/*.{netdev,network}` | `br-lan` enforces `MACAddressPolicy=none` and enables `DHCPServer=yes`, `IPv6SendRA=yes`, and `DHCPPrefixDelegation=yes` (advertising router DNS); `30-ppp-ipv6.network` acquires IPv6 RA + DHCPv6-PD on `ppp*`; `20-pon0.network` and VLAN `.example` templates live in `pon-core` |
| PPPoE dialing | `ppp` (`pppd`) | `/etc/ppp/peers/provider` (`.example` template) | Ships native `ppp@.service` (`pon-core` adds `After=pond@line0.service` drop-in), compatible with `pon`/`poff`, `usepeerdns`, and `+ipv6` |
| Firewall & offload | `nftables` | `/etc/nftables.conf`, `/etc/nftables.d/*.nft` | `flowtable` (`flags offload`) drives Airoha NPU PPE/WED; `pon0` is injected conditionally by `pon-core`'s `10-pon0.nft`, with PPPoE TCP MSS clamping and DHCPv6 client input rules (`ip6 daddr fe80::/10`) |
| LAN DNS cache & forwarder | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`, `/etc/dnsmasq.d/` | DNS-only on `br-lan`/`lo` port 53 (DHCP disabled); `networkd-resolvconf` yields to active `.pppd-backup.*` PPPoE DNS and resyncs on `ip-down`; `systemd-resolved` excluded |
| Wi-Fi 6 AP (HG5585F) | `hostapd` (`hostapd@wlan0`/`wlan1`) | `/etc/hostapd/wlan{0,1}.conf` (`.example` templates) | Radios stay off by default for security; uses official `openwrt/mt76` (+ local AN7581 NPU/WED patches) with `wed_enable=Y npu_enable=1` |
| Generic xPON control agent | `pond` + `ponctl` (`pondctl` symlink) | `/etc/pon/pon.conf` (standard INI) | Pure ISO C11 (`pon-userspace`, zero Rust/external deps); `pon-core` enables `pond@line0.service`, decoupled from SoC hardware via `pon_hal_ops_t` |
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

### 5.1 Generic Pure-C11 PON Service (`pond` / `ponctl` / `pon_hal_ops_t`)
DROS implements a vendor-neutral PON daemon and CLI in pure ISO C11 (`packages/pon-userspace/`, `-std=gnu11 -Wall -Wextra -Werror`, self-contained AES-128-CMAC, linking only `libc` and `libm`), split across `features/pon-core` (protocol/service layer) and `features/pon-airoha-xpon` (`requires: [pon-core]`, kernel modules + `10-pon0-gdm2.link`):

1. **Native Stage-1 init & epoch bounce (no shell pre-start wrapper)**: `pond@line0.service` runs `/usr/sbin/pond --config /etc/pon/pon.conf --line %i` directly (`ConditionPathExists=/etc/pon/pon.conf`, `RuntimeDirectory=pond`, `RestartPreventExitStatus=78`, and **omits `ProtectKernelTunables=yes`** so sysfs writes succeed). On startup:
   - Waits up to `dev_wait_timeout` (default 15 s; overridden by `PON_DEV_WAIT_TIMEOUT`). If no PON device/HAL appears (such as in QEMU `virt`), exits cleanly with code **`78` (`EX_CONFIG`)** instead of crash-looping.
   - Calls `hal->set_mode` (when configured), normalizes and calls `hal->set_identity`, and reads back the effective mode to select **OAM** (EPON) vs **OMCI** (GPON/XG-PON/XGS-PON).
   - If `pon_dev` is `IFF_UP` and either mode is `pending` or pending SN differs from `active_sn`, performs one `DOWN -> UP` **epoch bounce** via `SIOCSIFFLAGS`, brings the control netdev `IFF_UP`, and enters a single-threaded `ppoll()` loop (`AF_PACKET` + `0600` `/run/pond.<line>.sock` Unix IPC + `SIGINT`/`SIGTERM` cleanup + `pon_omci_agent_next_timeout_ms()`).
2. **Standard INI config & 3-tier identity defaults**: `/etc/pon/pon.conf` uses standard INI sections (`[line.<name>]`, `[omci.<name>]`, `[oam.<name>]`). Protocol cores contain zero hardcoded vendor/SoC strings; identity fields resolve in 3 tiers:
   - **Tier 1**: Explicit non-empty value in `/etc/pon/pon.conf`.
   - **Tier 2**: Hardware-derived (`vendor_id` extracted from 4 ASCII `[A-Z0-9]` bytes of `active_serial`; `equipment_id`/`hw_version`/`model` from DT `model`; `sw_version`/`fw_version` from `/etc/os-release`; `oam.chipset_id` from the HAL).
   - **Tier 3**: Generic `"DROS"` fallback.
3. **Unified CLI (`ponctl` & `pondctl` symlink)**: `/usr/sbin/ponctl` provides `show` (DOM + hardware registration + daemon protocol status), `status [--json]`, `mode [get|set]`, `identity [show|set]`, and `protocol <status|datapath|events>`, with `/usr/bin/pondctl -> ../sbin/ponctl` multicall compatibility.
4. **HAL abstraction (`pon_hal_ops_t`)**: Hardware-specific behavior is isolated behind `struct pon_hal_ops` in `packages/pon-userspace/src/include/pon/hal.h` (`open`, `close`, `read_hw_identity`, `get_mode`, `set_mode`, `set_identity`, `read_datapath`, `apply_datapath`, `clear_datapath`, `install_omci_msk`, `set_service_ready`, `format_status`), with `hal_linux_xpon.c` (Generic Netlink `xpon` v1 + sysfs) and `hal_mock.c` (deterministic host tests).

### 5.2 Protecting Native `br-lan` MAC (Preventing PPE Offload Failure)
On `HG5382A`, `gdm1`, `gdm4` (`lan1`), and `gdm2` (`pon0`) share the base MAC from `factory` NVMEM. `systemd-networkd` defaults to `MACAddressPolicy=persistent` (synthesizing a hash MAC from `machine-id`), which breaks Airoha PPE L2/L3 flowtable matching. `20-br-lan.netdev` enforces:

```ini
[NetDev]
Name=br-lan
Kind=bridge
MACAddressPolicy=none
```

### 5.3 Feature-Decoupled `nftables` Flowtable & Dynamic Wireless Enrollment
At boot time, `nftables.service` runs before `hostapd` creates `wlan0`/`wlan1`, and non-PON boards must not hardcode `pon0`:
- `/etc/nftables.conf` decouples board interfaces through `/etc/nftables.d/*.nft`: `router-core` defaults to `{ wan, lan1, lan2, lan3, lan4 }`, while `pon-airoha-xpon` ships `10-pon0.nft` redefining it to `{ pon0, lan1, lan2, lan3, lan4 }`.
- The `wifi-mt7916-wed` feature ships `/usr/libexec/nft-flowtable-wlan-hook`, invoked automatically via `hostapd` / `hostapd@` `ExecStartPost=` drop-ins to discover and enroll active wireless VAPs into the hardware flowtable.

### 5.4 Reliability on Battery-less (No-RTC) Devices
- **Clock continuity**: Ships Debian `fake-hwclock` plus `systemd-timesyncd` so cold boots do not reset to 1970 and break HTTPS APT certificate validation.
- **Hardware watchdog**: Configures `RuntimeWatchdogSec=30s` in `/etc/systemd/system.conf.d/00-watchdog.conf` for unattended recovery.
- **Clean port 53 division**: Excludes `systemd-resolved`; `systemd-networkd` handles `br-lan` addressing, DHCPv4, and IPv6 RA while `dnsmasq.service` (`dnsmasq-base`) serves DNS caching/forwarding on `br-lan`/`lo` port 53 with zero extra package bloat.

### 5.5 Headless First-Boot Network & SSH Security Policy
- **Default LAN**: `br-lan` is configured as `192.168.1.1/24` with `systemd-networkd` DHCPv4 / IPv6 RA advertising local `dnsmasq` as the DNS resolver so devices work out of the box without a serial cable.
- **SSH provisioning**:
  - When `SSH_AUTHORIZED_KEYS` is supplied at build time, keys are installed into `root`'s `authorized_keys` and password auth is disabled via `/etc/ssh/sshd_config.d/10-dros-auth.conf`.
  - Without keys, root starts with an empty password and mandatory first-login rotation. Use an isolated LAN; see the operations guide.
