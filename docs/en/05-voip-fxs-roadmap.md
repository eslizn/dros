# 05. VoIP (FXS/PCM) Technical Roadmap

> **Language / 语言**：[简体中文](../05-voip-fxs-roadmap.md) | **English** · [Docs Index](README.md) · [Project Home](../../README.en.md)

## 1. Upstream Status

FiberHome `HG5585F` (and related variants) includes an RJ11 analog phone port (FXS). Upstream Linux 6.18 and DROS's internalized patch queue support for AN7581 voice are currently at the **"SoC controller ready, board-level SLIC pending"** stage:

- **Ready (SoC layer)**: `targets/airoha/an7581/patches/6.18/10-openwrt-bsp/` (`250–252`, by Christian Marangi) already includes:
  - `sound/soc/airoha/an7581-pcm.c` (`pcm@1fbd0000`, supporting 8 kHz / 16 kHz, 2.048 MHz ZSI/PCM clock, up to 32 channels, 8/16-bit linear samples);
  - `an7581-afe` audio front-end platform driver.
- **Pending reverse-engineering (Board layer)**: Open-source device trees do not yet declare the external **SLIC codec** on `HG5382A` / `HG5585F` (commonly MaxLinear/Lantiq `PEF3201`/`PEF3100x`, Microsemi `Le964x`, or Skyworks `Si3217x`) or its SPI/ZSI chip-select, reset GPIO, IRQ pin, and power rails.

---

## 2. Modular Reservation (Zero Base Footprint Overhead)

To keep the default router image minimal while remaining plug-and-play once hardware pins are confirmed, DROS uses a three-part design (**kernel modules + DT Overlay + optional userspace Feature**):

### 2.1 Kernel Layer (Built as Modules `=m`)
`targets/airoha/an7581/kconfig/base.config` enables:
- `CONFIG_OF_OVERLAY=y` (runtime or FIT `.dtso` overlay loading)
- `CONFIG_SND_SOC=m`
- `CONFIG_SND_SOC_AN7581_PCM=m`
- `CONFIG_SND_SOC_SIMPLE_CARD=m`

When `voip-fxs-pcm` is disabled, these audio modules are not installed into the board rootfs (zero flash and RAM overhead).

### 2.2 Stock Firmware SLIC Hardware Probe
The repository includes a POSIX `sh` script `tools/hw-probe/extract-voip-hw.sh` for offline inspection of unpacked stock firmware or `.dtb` files to surface:
- Common SLIC driver/symbol clues (`pef` / `slic` / `le964` / `si3217` / `zarlink` / `proslic` / `dusun`);
- SPI bus, chip-select (CS), `pcm@1fbd0000` / `zsi` DT nodes;
- Voice/FXS reset GPIO definitions and stock userspace voice daemon references.

Example:
```sh
./tools/hw-probe/extract-voip-hw.sh /path/to/unpacked-stock-rootfs
```

### 2.3 Runtime DT Overlay (`.dtso`) & ALSA Mapping
Once board pins are confirmed, add an overlay under `targets/airoha/an7581/dts/` (e.g. `an7581-fiberhome-hg5585f-voip-slic.dtso`) wiring:
1. `spi` control bus and SLIC reset/irq GPIOs;
2. `&pcm` `ZSI`/`PCM` clock and timeslot settings;
3. `simple-audio-card` bridging CPU DAI (`&pcm`) and the SLIC codec to standard ALSA devices (`/dev/snd/pcmC0D0p` / `pcmC0D0c`).

---

## 3. Lightweight SIP Stack: `baresip-core`

Instead of a 15–25 MiB Asterisk deployment, the optional `features/voip-fxs-pcm` feature uses Debian's modular **`baresip-core`** SIP client:

- **Footprint**: ~**1.5 MiB** compressed. Even layered onto `HG5585F`, total `.itb` stays around Bookworm `~52.2 MiB` / Trixie `~56.3 MiB` (both below the `58 MiB` gate).
- **Standard FHS paths**: Config lives under `/etc/baresip/` (`config`, `accounts`, `modules`).
- **Audio & signaling**:
  - Uses the `alsa` backend (G.711 A-law/μ-law, G.722);
  - ISP IMS/VoIP VLANs (e.g. VLAN 46 / DHCP Option 120) are configured natively via `systemd-networkd`;
  - Hook state, DTMF, and ringing will be bridged by a minimal C helper watching SLIC sysfs/input/gpioevent nodes and driving `baresip`'s `ctrl_tcp` or local socket interface.

---

## 4. Phased Plan

1. **Phase V1 (Hardware confirmation)**: Run `extract-voip-hw.sh` against a stock `HG5585F` dump and inspect PCB markings to lock down the SLIC part and wiring.
2. **Phase V2 (Driver & `.dtso` bring-up)**: Port/enable the SLIC codec driver and `.dtso`, verify `aplay -l` / `arecord -l` enumeration, and pass local loopback testing.
3. **Phase V3 (SIP calls)**: Enable `voip-fxs-pcm`, validate `baresip-core` IMS registration, and verify bidirectional voice calls.
