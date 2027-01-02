# DROS Documentation

> **Language / 语言**：[简体中文](../README.md) | **English** · [Project Home](../../README.en.md)

This directory mirrors the complete DROS (Debian-based Router Operating System) technical documentation in English, covering flashing and operations, new device porting, architecture, flash trimming, upstream patch pipelines, and end-to-end acceptance evidence.

---

## Getting Started & Operations

- [07. Flashing, Daily Operations & Rollback Guide](07-flashing-and-operations.md) — Flash chip checks and `factory` backup, `uboot-an758x` Web Recovery installation, first-boot `64 MiB` auto-reserve, xPON/VLAN/PPPoE/offload configuration, live atomic `fit-sysupgrade` and `--rollback`, and offline VoIP SLIC probing.

## Porting New Devices & Platforms

- [04. Board Porting Guide & FiberHome Variant Specs](04-board-porting-guide.md) — `board.yaml` (`dros.io/v1alpha1`) schema and `inherits` merge rules, the 9 plug-and-play `features/` modules (including `pon-core` / `pon-airoha-xpon` dependency expansion), FiberHome hardware comparison, `factory` NVMEM layout, and SOPs for same-SoC and non-Airoha PON SoC (`struct pon_hal_ops`) onboarding.

## Architecture & Internals

- [01. Layered Architecture & Native Debian Control Plane](01-architecture.md) — Five architectural invariants, four-layer orthogonal model, mainline `ubiblock` + `fdtget` + `losetup` boot flow, native Debian FHS mapping, pure-C11 generic PON service (`pond` / `ponctl` / `/etc/pon/pon.conf`), hardware offload loop, and runtime hardening measures.
- [02. Storage Layout, Memory Gates & Trimming](02-storage-and-trimming.md) — 256 MiB Parallel NAND and UBI volume contract, 512 MiB DDR4 memory map and dual hard gates (`.itb <= 58 MiB`, raw `Image <= 36 MiB`), four-tier lossless `mmdebstrap` trimming, measured sizes for all 3 images, and OverlayFS cross-version shadowing protection.
- [03. 2D Build Matrix & Upstream Patch Pipeline](03-upstream-and-patches.md) — `Kernel Stream × Debian Suite × Board` matrix with shared kernel `.deb`s, direct official upstreams and internalized components, single-directory `10-openwrt-bsp` provenance with a three-layer zero-fuzz patch queue, `dros_build.sync` rebasing workflow, and four automated CI gates.
- [05. VoIP (FXS/PCM) Technical Roadmap](05-voip-fxs-roadmap.md) — AN7581 ASoC PCM readiness, kernel module and DT Overlay reservation, `extract-voip-hw.sh` stock firmware probe, lightweight `baresip-core` integration, and phased bring-up plan.

## Acceptance & Quality

- [06. M1 End-to-End Acceptance Report](06-acceptance-report.md) — Gate 1–4 verdicts, 294 zero-fuzz patches (direct `openwrt/openwrt` + internalized `dros/airoha-pon`), kernel/internalized-module/NPU-hardening/pure-C11-PON SHA256s, production `.itb` audit data, QEMU `nandsim` evidence (including `pond` exit code `78` without hardware), and defect fixes.
