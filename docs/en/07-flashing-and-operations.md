# 07. Flashing, Daily Operations & Rollback Guide

> **Language / 语言**：[简体中文](../07-flashing-and-operations.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

> [!WARNING]
> Flashing ONU firmware carries the risk of bricking your device or losing unique factory calibration data. Always **back up the full stock flash and `factory` partition** first, and verify your hardware revision and NAND chip model.

---

## 1. Pre-Flash Hardware Checks & Stock Backup

### 1.1 NAND Chip Check (Important)
- **FiberHome `HG5382A` notice**: Some batches use Winbond `W29N02KVSIAF` Parallel NAND. Confirm your flash ID matches your `pbs05/uboot-an758x` BL2/U-Boot build via stock Telnet/UART before flashing.
- **Ethernet port selection**: Connect your PC to a Gigabit LAN port (`lan2`–`lan4`) when accessing `uboot-an758x` Web Recovery, rather than the external 2.5GbE port.

### 1.2 Full Backup & `factory` Conversion
1. Follow [pbs05/an758x-stock2ubi](https://github.com/pbs05/an758x-stock2ubi) to back up every stock MTD partition and UBI volume (especially `factory`, `bl2`, and a full flash dump).
2. Convert the stock FiberHome `factory` dump into a standard 1 MiB UBI `factory` volume using [pbs05/fiberhome-factory](https://github.com/pbs05/fiberhome-factory) (optical calibration at `0x0000`, MT7916 EEPROM at `0x1000`, base MAC at `0x2000`, PON SN at `0x2010`).

---

## 2. Flashing DROS via `uboot-an758x` Web Recovery

1. **Enter recovery mode**: Hold **Reset** ~1 second after power-on, set your PC to `192.168.0.2/24` (or use DHCP), and open `http://192.168.0.1/`.
2. **Initial layout migration (first time moving from stock only)**:
   - Run **Rebuild UBI**;
   - Flash the matching `*-bl31-u-boot.fip`;
   - Restore the converted 1 MiB calibration image to the **`factory`** UBI volume.
3. **Upload the matching `.itb` image**:
   - `HG5382A` → `dros-<suite>-6.18-fiberhome_hg5382a.itb` (`loadaddr=0x8c000000`, wired NPU firmware)
   - `HG5585F-CT` (2.5GbE) → `dros-<suite>-6.18-fiberhome_hg5585f-ct.itb` (`loadaddr=0x8a000000`, MT7916 WED NPU firmware)
   - `HG5585F-CU` (all 1GbE) → `dros-<suite>-6.18-fiberhome_hg5585f-cu.itb` (`loadaddr=0x8a000000`, MT7916 WED NPU firmware)
   - Upload under **Install system**, wait for verification/write to finish (never cut power), then click **Boot system**.
4. **Automatic `64 MiB` staging reserve on first boot**:
   - When `uboot-an758x` first creates a dynamic `rootfs_data` volume, it consumes 100% of remaining LEBs as an unformatted volume.
   - DROS's `initramfs` (`overlay-ubi`) detects that the volume is empty and has less than `64 MiB` unallocated, **automatically removes and recreates `rootfs_data` with a `64 MiB` reserve**, and mounts UBIFS (`compr=zstd`) so live atomic `fit-sysupgrade` and `--rollback` work immediately without editing U-Boot env vars.

---

## 3. Day-1 Access & Core Configuration (Native Debian FHS)

### 3.1 Login & Default Network
- `br-lan` defaults to **`192.168.1.1/24`** with `systemd-networkd` DHCPv4, IPv6 RA, and **DHCPv6 prefix delegation (`DHCPPrefixDelegation=yes`)** enabled, while `dnsmasq.service` (`dnsmasq-base`) serves DNS caching and forwarding on `br-lan` / `lo` port 53 (upstream DNS syncs automatically from PPPoE `usepeerdns` or `systemd-networkd` `networkd-resolvconf`, yielding while PPP is active and resyncing on disconnect; custom rules live in `/etc/dnsmasq.d/*.conf`).
- **SSH access**:
  - If `SSH_AUTHORIZED_KEYS` was supplied at build time: sign in as `root@192.168.1.1` with your key (password login disabled).
  - Otherwise, connect directly on an isolated LAN with `ssh -tt root@192.168.1.1`. The initial password is empty and must be changed immediately. Only clients on `192.168.1.0/24` connecting to `192.168.1.1` can use empty-password SSH. Reconnect after changing it. Anyone on that LAN may claim first login. Upgrading from admin-based images disables admin and uses the new root credentials. Host keys are generated per device.
- Keep `MACAddressPolicy=none` in `20-br-lan.netdev` so `systemd-networkd` does not synthesize a random bridge MAC and break Airoha NPU PPE offload.

### 3.2 Configuring xPON Registration (`/etc/pon/pon.conf`)
1. Edit the standard INI file `/etc/pon/pon.conf` with your ISP's `[line.line0]` `mode` (`xgpon`, `xgspon`, `epon-10g-1g`, or `epon-10g-10g`), `serial_number`, `registration_id`, and `[omci.line0]` / `[oam.line0]` `loid` / `loid_password` fields (unset values auto-derive from hardware and `/etc/os-release`, falling back to `"DROS"`).
2. PON boards (`pon-core` + `pon-airoha-xpon`) pre-enable `pond@line0.service` out of the box; restart it after editing `/etc/pon/pon.conf`:
   ```sh
   systemctl restart pond@line0
   journalctl -u pond@line0 -f
   ```
   > `pond` performs native Stage-1 init and conditional epoch bounce directly (no shell pre-start wrapper): it executes `/usr/sbin/pond --config /etc/pon/pon.conf --line line0`, configures mode/identity, selects OMCI or OAM from the effective mode, and brings up the control netdev. Without PON hardware (e.g. QEMU `virt`), it exits cleanly with code `78` (`EX_CONFIG`) instead of crash-looping.
3. Inspect optical DOM power, registration, and protocol status:
   ```sh
   ponctl show
   ponctl --device pon0 status
   ponctl protocol status --line line0
   ponctl protocol datapath --line line0
   ```
   > The multicall symlink `pondctl` also supports `pondctl status --line line0`, `pondctl datapath --line line0`, and `pondctl events --line line0 --after 0`.

### 3.3 Internet VLAN, PPPoE / IPoE, IPv6-PD, Wi-Fi 6 AP & Hardware Offload
> The image pre-installs `ppp@.service` (with a `pon-core` drop-in `After=pond@line0.service`), `/etc/ppp/peers/provider.example`, `30-ppp-ipv6.network` (requests IPv6 RA default route + DHCPv6-PD prefix on `ppp*` links with `+ipv6` and delegates to `br-lan`), and `pon0` VLAN example templates.

- **VLAN + PPPoE** (e.g. ISP Internet VLAN `41`; for untagged lines skip the VLAN copies and use `nic-pon0`):
  ```sh
  mkdir -p /etc/systemd/network/20-pon0.network.d
  cp /etc/systemd/network/20-pon0-vlan.conf.example /etc/systemd/network/20-pon0.network.d/vlan.conf
  cp /etc/systemd/network/30-pon0.41.netdev.example /etc/systemd/network/30-pon0.41.netdev
  cp /etc/systemd/network/31-pon0.41.network.example /etc/systemd/network/31-pon0.41.network
  # Adjust interface names and Id if your ISP VLAN differs from 41
  networkctl reload

  cp /etc/ppp/peers/provider.example /etc/ppp/peers/provider
  chmod 0640 /etc/ppp/peers/provider
  # Replace nic-wan with nic-pon0.41 and set your username (keep noauth, usepeerdns, +ipv6)
  # Add '"your_account" * "your_password" *' to /etc/ppp/chap-secrets and /etc/ppp/pap-secrets
  systemctl enable --now ppp@provider.service
  ```
- **IPoE / Dynamic DHCP**:
  - Tagged VLAN: copy the three VLAN templates above, uncomment `DHCP=yes`, `IPv6AcceptRA=yes`, and the `[DHCPv6]` / `[IPv6AcceptRA]` blocks in `31-pon0.41.network`, then run `networkctl reload`.
  - Untagged: add `/etc/systemd/network/20-pon0.network.d/dhcp.conf` with `[Network]` `DHCP=yes`, `IPv6AcceptRA=yes`, `[DHCPv6]` `WithoutRA=solicit`, and `[IPv6AcceptRA]` `DHCPv6Client=always`, then run `networkctl reload`.
- **Enabling dual-band Wi-Fi 6 AP on `HG5585F-CT/CU` (radios off by default)**:
  ```sh
  cp /etc/hostapd/wlan0.conf.example /etc/hostapd/wlan0.conf
  cp /etc/hostapd/wlan1.conf.example /etc/hostapd/wlan1.conf
  chmod 0600 /etc/hostapd/wlan0.conf /etc/hostapd/wlan1.conf
  # Edit country_code, ssid, and wpa_passphrase (>= 8 chars) in both files
  systemctl enable --now hostapd@wlan0.service hostapd@wlan1.service
  ```
- **Hardware offload check**:
  - `/etc/nftables.conf` + `/etc/nftables.d/10-pon0.nft` enable `flowtable` `flags offload` on wired ports `{ pon0, lan1, lan2, lan3, lan4 }` (with built-in PPPoE TCP MSS clamping, DHCPv6 client input rules, and `icmpv6`), while `/etc/sysctl.d/20-router-forwarding.conf` enables global IPv4/IPv6 forwarding.
  - On `HG5585F`, `12-wlan-mt7916.link` preserves predictable `wlan0`/`wlan1` names and factory EEPROM MACs, and `hostapd.service.d` / `hostapd@.service.d` drop-ins invoke `/usr/libexec/nft-flowtable-wlan-hook` automatically on start to enroll active wireless VAPs into the hardware flowtable.
  - Run `nft list flowtables` to confirm active offloaded interfaces.

### 3.4 Online `apt` Packages, WireGuard / USB Backup WAN & Kernel Protection
```sh
apt update && apt install -y tcpdump iperf3 wireguard-tools
```
- `02compress-indexes` and `01nodoc` keep `apt update` indexes around ~14 MiB on disk and automatically exclude man/doc/locale bloat on new installs.
- The kernel ships `CONFIG_WIREGUARD=m`, USB Ethernet / 4G-5G tethering backup WAN modules (`r8152`, `cdc_ether`, `cdc_ncm`, `rndis_host`), and removable storage `vfat`/`exfat`/`ntfs3` modules ready for immediate use.
- `00-hold-kernel` pins `linux-image-*`, `airoha-pon-modules`, `airoha-mt76-modules`, and `initramfs-overlay-ubi` at `Pin-Priority: -1` so `apt upgrade` never drifts out of sync with the kernel inside `fit`.

### 3.5 Hardware Temperature & Optical DOM Monitoring
The kernel ships built-in `CONFIG_HWMON=y` and `CONFIG_THERMAL_HWMON=y` (while pruning unrelated `arm64` `defconfig` `CONFIG_SENSORS_*` drivers), exposing onboard sensors out of the box:

| Sensor Source | Supported Boards | Interface / Sysfs Path | Notes |
| --- | --- | --- | --- |
| Airoha AN7581 SoC Main (`cpu-thermal`) | All 3 boards | `/sys/class/thermal/thermal_zone0/temp` and `/sys/class/hwmon/hwmon*/temp1_input` | Automatically bridged to `hwmon` via `THERMAL_HWMON` |
| Airoha AN7581 CPU Die (`cpu-die-thermal`) | All 3 boards | `/sys/class/thermal/thermal_zone1/temp` and `/sys/class/hwmon/hwmon*/temp1_input` | Automatically bridged to `hwmon` via `THERMAL_HWMON` |
| MaxLinear GPY211C 2.5GbE PHY | `HG5382A`, `HG5585F-CT` | `/sys/class/hwmon/hwmon*/temp1_input` | Built into `mxl-gpy` (auto-selects `CONFIG_POLYNOMIAL=y`) |
| MediaTek MT7916D Wi-Fi 6 | `HG5585F-CT`, `HG5585F-CU` | `/sys/class/hwmon/hwmon*/{temp1_input,temp1_crit,temp1_max,throttle1}` | Registered once `mt7915e` loads and radios initialize |
| PON Optical Frontend / BOSA (DOM) | All 3 boards | `ponctl show` / `ponctl --device pon0 status` | Reports `temperature_celsius` and Rx/Tx optical power |

Zero-dependency readout (`sysfs` temperatures are in millidegrees Celsius; divide by `1000` for `°C`):
```sh
for d in /sys/class/hwmon/hwmon*; do
  name=$(cat "$d/name" 2>/dev/null)
  for t in "$d"/temp*_input; do
    [ -r "$t" ] || continue
    raw=$(cat "$t")
    printf '%s (%s): %s.%03d C\n' "$name" "${t##*/}" "$((raw / 1000))" "$((raw % 1000))"
  done
done
ponctl show
```
For formatted `sensors` output, install the standard Debian package:
```sh
apt update && apt install -y lm-sensors && sensors
```

---

## 4. Live Atomic Upgrades, Instant Rollback & Factory Reset

### 4.1 Routine Online Upgrade (Preserves Config & Whitelist)
```sh
fit-sysupgrade /tmp/dros-bookworm-6.18-fiberhome_hg5382a.itb
reboot
```
- Before flashing, validates the `<= 58 MiB` ceiling, board `compatible`, all four component ranges and checksums, then compares staged bytes with the source before swapping (checksums are not signatures; use trusted images only).
- Saves manually installed packages minus the image baseline to `/var/backups/apt-manual.list` (and if upgraded externally via `ubiupdatevol` while keeping `rootfs_data`, `overlay-ubi` synthesizes `/var/backups/apt-manual.list` from `dpkg/status` before purging the stale upper layer).
- Stages the new image into `fit.new`, settles `udev`, and runs **`ubirename /dev/ubi0 fit fit.old fit.new fit`** atomically (no `ubiblock` `-EBUSY`).
- On the next boot, `overlay-ubi` detects the new `/etc/image-id`, preserves `/etc`, `/root`, `/home`, and `/etc/sysupgrade.conf` entries, and purges stale `/usr`, `/lib`, and `/var/lib/dpkg` layers. Reinstall prior third-party packages anytime with:
  ```sh
  apt-restore-packages
  ```

### 4.2 One-Command Atomic Rollback (`--rollback`)
If a new image boots with issues, swap straight back to `fit.old` without re-uploading anything:
```sh
fit-sysupgrade --rollback
reboot
```
> `--rollback` validates `fit.old` (board `compatible` and all four component digests), then atomically swaps `fit` and `fit.old` via `ubirename /dev/ubi0 fit fit.old fit.old fit` (running `--rollback` again toggles back).

### 4.3 Physical Reset Button Factory Reset & Reclaiming the `64 MiB` Reserve
- **Hardware Reset Pinhole (while DROS is running, via `router-buttons.service`)**:
  - **Hold `< 5s`**: The power LED (`*:power`) blinks slowly (`300ms` on / `300ms` off); releasing early cancels safely and restores steady-on with no reboot.
  - **Hold `>= 5s`**: After verifying `/run/overlay` is mounted as `UBIFS`, the daemon creates and `fsync`s `.factory-reset` and switches the power LED to fast blink (`50ms` on / `50ms` off). **Release the button on fast blink** to reboot into a freshly flashed state (releasing before boot prevents holding `GPIO35` low into U-Boot HTTP recovery; a stuck button auto-reboots at `15s`).
  - **Scope**: Wipes `rootfs_data` (`/etc`, `/root`, `/home`, and manually installed `apt` packages) while preserving `bl2`, `fip`, `ubootenv*`, `factory` (MAC / optical calibration / Wi-Fi EEPROM), and the current `fit` firmware volume. On legacy full-disk installs, the next boot also reclaims the `64 MiB` atomic-upgrade reserve.
  - **Contrast with power-on recovery**: **Holding Reset while powering on** enters `uboot-an758x` Web Recovery (`http://192.168.0.1/`) for flashing `.itb` images; **holding Reset `>= 5s` while DROS is running** performs a factory reset.
  - **`HG5585F` Wi-Fi button**: `KEY_RFKILL` is handled natively by kernel `CONFIG_RFKILL_INPUT=y` without needing a userspace hook.
- **Reclaiming the `64 MiB` Reserve on Legacy Full-Disk Installs (manual / recovery fallback)**: If an older install filled 100% of `ubi0` with `rootfs_data` and `fit-sysupgrade` reports `insufficient free PEBs`:
  - **Option A (destructive reset)**: Back up all user data, then run `touch /run/overlay/.factory-reset && sync && reboot` (or hold the physical Reset pinhole `>= 5s` until fast blink and release). Once the reserve exists, retry the upgrade. A failed `fit-sysupgrade -n` no longer schedules a reset.
  - **Option B (destructive Web Recovery reflash)**: `uboot-an758x` Web Recovery (`http://192.168.0.1/`) removes `rootfs_data` before staging `fit.new` (**wiping all user config and data**), so back up `/etc`, `/root`, and `/home` off-device first. Routine config-preserving upgrades must use in-OS `fit-sysupgrade`.

---

## 5. Offline VoIP SLIC Hardware Probing

Run the host probe script against an unpacked stock FiberHome firmware tree or `.dtb` to locate the onboard SLIC chip, SPI chip-select, and reset GPIOs:

```sh
./tools/hw-probe/extract-voip-hw.sh /path/to/unpacked-stock-rootfs
./tools/hw-probe/extract-voip-hw.sh /path/to/stock.dtb
```

See [05-voip-fxs-roadmap.md](05-voip-fxs-roadmap.md) for the VoIP bring-up roadmap.

---

## 6. Release Pipeline & Artifact Verification (Tag / Manual)

Releases are built and published by the dedicated [`.github/workflows/release.yml`](../../.github/workflows/release.yml) workflow (least-privilege `contents: read` globally, with `contents: write` scoped strictly to the final publish job), embedding upstream versions automatically:

- **Composite version format**: Resolves the live Debian point release (e.g. `12.15`) and locked kernel version from `upstreams.lock.yaml` (e.g. `6.18.71`):
  - Versioned releases: `v<dros_ver>-deb<deb>-k<kern>` (e.g. `v0.1.0-deb12.15-k6.18.71`, pre-release `v0.1.0-rc1-deb12.15-k6.18.71`).
  - Untagged rolling releases: reuses the single fixed Git tag **`latest`** while titles and asset names carry `latest-deb12.15-k6.18.71` (force-updates `latest` and prunes stale assets from prior upstream versions).
- **Tag trigger (`v*`)**: All 3 matrix `.itb` images (`3` boards × `bookworm`) must pass Gate 4 QEMU `nandsim` verification. Full composite tags are validated against upstream versions; short SemVer tags (e.g. `v0.1.0`) are auto-expanded to composite tags and the temporary short tag is removed from remote after publishing.
- **Manual trigger (`workflow_dispatch`)**: Leave `release_tag` empty for rolling `latest`. Default `publish_mode` is `auto` (formal versions publish as **Release**, pre-releases and `latest` publish as **Pre-release**; `release`, `prerelease`, `draft`, and `artifacts-only` remain selectable), with `boards` / `suites` filters and a manual-only `skip_qemu` override.
- **Release assets & checksum check**: Ships versioned `dros-<version>-<board>.itb` images, `dros-debs-<version>-arm64.tar.gz` (reproducible tarball of self-built kernel and userspace `.deb` packages), `release-manifest.json` (with `debian_version`, `kernel_version`, and locked upstream metadata), and `SHA256SUMS`. Verify downloads with:
  ```sh
  sha256sum -c SHA256SUMS
  ```
- **Local bundle assembly**: Preview the label with `PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0`, then run `PYTHONPATH=tools python3 -m dros_build release prepare --tag <tag> --version-label <label> --images-dir out --kernel-deb-dir build/debs/kernel --userspace-deb-dir build/debs/userspace --out-dir release-out` (add `--allow-partial` if you only built a subset of boards).
- **Private repo note**: If GitHub Actions jobs fail immediately with zero steps on a private repo, check Actions permissions/billing quota under repository Settings or attach a self-hosted runner.

