# DROS 文档中心

> **语言 / Language**：**简体中文** | [English](en/README.md) · [项目主页](../README.md)

这里汇总了 DROS（Debian-based Router Operating System，基于 Debian 的路由器操作系统）的刷机运维、新设备移植、系统架构、裁剪优化、上游补丁流水线与端到端验收记录。按阅读目标分为以下四组：

---

## 快速上手与日常运维

- [07. 实机刷机、日常运维与故障回滚指南](07-flashing-and-operations.md) — 闪存颗粒核查与原厂 `factory` 备份、通过 `uboot-an758x` Web 恢复页刷入、首启自动预留 `64 MiB`、xPON/VLAN/PPPoE/硬件卸载配置、`fit-sysupgrade` 在线原子升级与 `--rollback` 回滚、VoIP 离线探测。

## 新设备与新平台移植

- [04. 板级扩展规范与烽火双机型移植指南](04-board-porting-guide.md) — `board.yaml`（`dros.io/v1alpha1`）字段规范与 `inherits` 继承合并规则、9 个即插即用 Feature 模块清单（含 `pon-core` / `pon-airoha-xpon` 依赖自动展开）、烽火三款机型硬件差异、`factory` NVMEM 布局，以及同平台与异构 PON SoC（`struct pon_hal_ops` 后端）接入 SOP。

## 系统架构与核心机制

- [01. 总体分层架构与原生 Debian 控制面](01-architecture.md) — 五大架构不变量、四层正交解耦模型、主线 `ubiblock` + `fdtget` + `losetup` 启动链路、原生 Debian FHS 映射、纯 C11 通用 PON 服务架构（`pond` / `ponctl` / `/etc/pon/pon.conf`）、硬件卸载闭环以及运行时关键暗坑加固。
- [02. 闪存布局、内存红线与无损裁剪规范](02-storage-and-trimming.md) — 256 MiB Parallel NAND 与 UBI 卷契约、512 MiB DDR4 内存映射与双红线门禁（`.itb <= 58 MiB`、裸 `Image <= 36 MiB`）、`mmdebstrap` 四级无损裁剪、6 份镜像实测体积表及 OverlayFS 跨版本防遮蔽机制。
- [03. 二维版本矩阵与上游补丁追踪流水线](03-upstream-and-patches.md) — `Kernel Stream × Debian Suite × Board` 矩阵与内核共享去重、官方直连上游与仓内内化组件清单、单目录 `10-openwrt-bsp` 交错溯源与三层零偏移补丁队列、`dros_build.sync` 自动同步变基流程及四道 CI 验证门禁。
- [05. VoIP 电话口（FXS/PCM）技术路线](05-voip-fxs-roadmap.md) — AN7581 ASoC PCM 控制器现状、内核模块与 DT Overlay 预留、`extract-voip-hw.sh` 原厂探测工具、`baresip-core` 轻量化集成及三阶段落地计划。

## 端到端验收报告

- [06. DROS M1 端到端验收报告](06-acceptance-report.md) — Gate 1–4 验收结论、294 枚零偏移补丁队列（直连 `openwrt/openwrt` + 内化 `dros/airoha-pon`）、内核/内化驱动/NPU 加固/纯 C11 通用 PON 二进制 SHA256、生产 `.itb` 审计数据、QEMU `nandsim` 验收实录（含 `pond` 无硬件退出码 `78`），以及问题修复记录。
