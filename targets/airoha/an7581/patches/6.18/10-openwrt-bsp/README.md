# `10-openwrt-bsp/` (Linux 6.18)

存放 Airoha AN7581/AN7583 的 SoC、NPU PPE、PCS、PON 通路与并行 NAND 补丁，采用单目录溯源标记：

- **上游一致补丁**：来自 `openwrt/openwrt` (`target/linux/airoha/patches-6.18/`) 且 diff 正文一致的补丁，头部标记：
  - `X-Upstream-Source: openwrt/openwrt`
  - `X-Upstream-Commit: 40216cca3332c8b60d73af2645280007caf796a6`
  - `X-Upstream-Path: target/linux/airoha/patches-6.18/<patch>`
- **DROS 内化维护补丁**：上游 `openwrt/openwrt` 中缺失或已针对 PON/FiberHome/AN7581 调整或重基的补丁，头部标记：
  - `X-Upstream-Source: dros/airoha-pon`
- **零偏移规范**：所有补丁必须以 `git apply --check` 零 fuzz、零 offset 通过。
