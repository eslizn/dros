# Origin and License

The kernel module sources and optical frontend firmware in this directory were
internalized from the pre-internalization `openwrt-pon-drivers` repository:

- **Pre-internalization upstream commit**: `bea1486fc63c4ad4c381fb179848b64b1a64e04b`
- **License**: `GPL-2.0-only` (SPDX-License-Identifier: `GPL-2.0-only` across the
  driver C sources and Makefiles)

## Internalized Layout

- `src/airoha-pon-frontends/src/` — copied from `openwrt-pon-drivers/airoha-pon-frontends/src/`
  (`airoha-pon-frontend-core`, `airoha-en7572`, `airoha-paged-bosa`).
- `src/airoha-xpon/src/` — copied from `openwrt-pon-drivers/airoha-xpon/src/`
  (`airoha-xpon`).
- `firmware/airoha/en7572/` — copied from `openwrt-pon-drivers/airoha-pon-frontends/firmware/`:
  - `A60993.elf.pm` (`7a8926b4637f8b7220cf69f11c87f9d9f149cad756dafec9b0fa409cfb342d89`)
  - `A60993.elf.dm` (`47fbdedacca6a861d02375dbec7d8cbd247e65d5260217b9ac286d9d5421713a`)
