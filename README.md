# Bifrost OS

**原汁原味、极致精简、支持光猫（xPON）与多上游版本追踪的 Debian 路由器操作系统。**

Bifrost OS 基于官方 Debian（`arm64`，`bookworm` / `trixie`）构建，面向 Airoha AN7581 等光猫路由一体机平台，在保留完整 `glibc`、`systemd` (PID 1)、`apt`/`dpkg` 与标准 `initramfs-tools` 生态的同时，结合只读 SquashFS + 可写 UBIFS（`zstd`）OverlayFS 与 `nftables` / NPU 硬件流表卸载，实现小体积、防掉电损坏、可与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) 无缝互刷的原生 Debian 路由系统。

---

## 核心设计原则

- **原生 Debian FHS，零私有目录**：不引入 `/etc/bifrost/` 或 OpenWrt 风格的 `/etc/config/`、`/etc/board.json`；网络、防火墙、拨号、Wi-Fi、PON 与 VoIP 全部遵循标准 Debian 路径（`/etc/systemd/network/`、`/etc/nftables.conf`、`/etc/ppp/peers/`、`/etc/hostapd/`、`/etc/dnsmasq.d/`、`/etc/pon/pon.conf`、`/etc/baresip/`）。
- **目标机零 Python、单一职责小工具**：构建与补丁追踪流水线（`tools/`）运行于宿主机/CI（Python 3.12）；目标机固件仅含标准 POSIX `sh`、`systemd` 单元与 Rust 二进制（`airoha-pond`/`ponctl`），不造巨型私有管家 CLI。
- **纯主线 FIT 挂载，零 `fitblk` 补丁**：依托主线内核 `CONFIG_MTD_UBI_BLOCK=y`，在标准 Debian `initramfs-tools` 中通过 `ubiblock` + `fdtget` + `losetup` 零拷贝挂载 FIT 内嵌 SquashFS，彻底消除 OpenWrt 树外 `fitblk.c` 内核补丁。
- **双内存窗口硬门禁**：严格守住 FIT `.itb <= 58 MiB`（兼容 U-Boot `$loadaddr=0x90000000` 与 `$verifyaddr=0x94000000` 的 `64 MiB` 校验跨度）与解压后裸内核 `Image <= 36 MiB`（保护 `HG5382A` 的 `0x8c000000` 解压窗口）。
- **安全跨版本升级与硬件防护**：按板分流 NPU 固件（纯有线 vs MT7916 WED）、全系禁用 `eip93` 防 DMA 反转、`apt` 锁定内核层包、`initramfs` 基于 `/etc/image-id` 清理旧 `upperdir` 系统层防动态库/dpkg 遮蔽。

---

## 四层正交架构

```text
+------------------------------------------------------------------------+
| 4. suites/    Debian 发行版层 (common, trixie, bookworm)               |
|               APT 源、无损裁剪规则 (01nodoc / 02compress-indexes)      |
+------------------------------------------------------------------------+
| 3. features/  软硬件能力层 (router-core, pon-airoha-xpon,              |
|               offload-airoha-ppe, wifi-mt7916-wed, usb3, voip-fxs-pcm) |
+------------------------------------------------------------------------+
| 2. boards/    板级声明层 (board.yaml + inherits 变体继承)              |
|               hg5382a | hg5585f-common -> hg5585f-ct / hg5585f-cu      |
+------------------------------------------------------------------------+
| 1. targets/   SoC BSP 层 (airoha/an7581: Kconfig, DTS, 3层补丁队列)    |
+------------------------------------------------------------------------+
```

---

## 首期支持设备矩阵（Phase 1）

| 设备 ID | 型号 | SoC / 存储 | `kernel_loadaddr` | 有线网口 | 无线 / USB | NPU 固件 | 实测 `.itb` 体积 (`≤ 58 MiB`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 256M Parallel NAND | `0x8c000000` | `lan1` 2.5G (GPY211C) + `lan2..4` 1G | 无 | `airoha-en7581-npu-firmware` | Bookworm `49.0 MiB` / Trixie `53.0 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 256M Parallel NAND | `0x8a000000` | `lan1` 2.5G (GPY211C) + `lan2..4` 1G | MT7916D Wi-Fi 6 (WED) + USB 3.0 | `airoha-en7581-mt7916-npu-firmware` | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 256M Parallel NAND | `0x8a000000` | `lan1..4` 全千兆 (`gsw_port1..4`) | MT7916D Wi-Fi 6 (WED) + USB 3.0 | `airoha-en7581-mt7916-npu-firmware` | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |

---

## 标准 Debian FHS 路径映射

| 业务域 | 组件 | 配置文件路径 |
| :--- | :--- | :--- |
| 网口命名 / L2 / L3 / VLAN | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| 防火墙与硬件流表卸载 | `nftables` | `/etc/nftables.conf` |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DHCPv4 / DNS | `dnsmasq-base` | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` |
| Wi-Fi 6 AP（仅 HG5585F） | `hostapd` | `/etc/hostapd/hostapd.conf` |
| xPON 协议栈（OMCI / OAM） | `airoha-pond` + `ponctl` | `/etc/pon/pon.conf` |
| 升级保留白名单 | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP 软电话（可选 Feature） | `baresip-core` | `/etc/baresip/` |

---

## 快速使用（宿主机校验、构建与 QEMU 验收）

```bash
# 校验仓库四层配置、依赖互斥、上游锁与内存窗口策略
PYTHONPATH=tools python3 -m bifrost_build validate

# 查看解析后的板级依赖、NPU 固件分流与 LoadAddr
PYTHONPATH=tools python3 -m bifrost_build board list
PYTHONPATH=tools python3 -m bifrost_build board show fiberhome_hg5382a
PYTHONPATH=tools python3 -m bifrost_build board show fiberhome_hg5585f-ct
PYTHONPATH=tools python3 -m bifrost_build board show fiberhome_hg5585f-cu

# 输出 GitHub Actions 使用的二维去重构建矩阵 JSON
PYTHONPATH=tools python3 -m bifrost_build matrix list --json

# 查看上游仓库锁定状态与三层补丁队列概况
PYTHONPATH=tools python3 -m bifrost_build upstream status

# 构建内核、用户态 .deb 与指定板卡/发行版 FIT .itb 镜像
PYTHONPATH=tools python3 -m bifrost_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m bifrost_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m bifrost_build build image --board fiberhome_hg5382a --suite trixie --kernel-stream 6.18

# 执行端到端 QEMU aarch64 + nandsim 验收（含满盘缩容、原子升级、双向回滚与上层对账）
PYTHONPATH=tools python3 -m bifrost_build verify qemu \
  --image out/bifrost-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

运行测试与静态检查：

```bash
PYTHONPATH=tools pytest -v tools/tests
ruff check tools
shellcheck -s sh \
  packages/initramfs-overlay-ubi/hooks/overlay-ubi \
  packages/initramfs-overlay-ubi/scripts/bifrost-ubi \
  packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi \
  packages/initramfs-overlay-ubi/sbin/apt-restore-packages \
  packages/airoha-pon-userspace/libexec/pon-line-init \
  packages/fit-ubi-upgrade/sbin/fit-sysupgrade \
  features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook \
  tools/hw-probe/extract-voip-hw.sh
```

---

## 设计文档索引

1. [总体分层架构与原生 Debian 控制面](docs/01-architecture.md)
2. [闪存布局、内存红线与无损裁剪规范](docs/02-storage-and-trimming.md)
3. [二维版本矩阵与上游补丁追踪流水线](docs/03-upstream-and-patches.md)
4. [板级扩展规范与烽火双机型移植指南](docs/04-board-porting-guide.md)
5. [VoIP 电话口（FXS/PCM）技术路线](docs/05-voip-fxs-roadmap.md)
6. [M1 端到端验收报告](docs/06-acceptance-report.md)
7. [实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)

---

## 免责声明

本项目用于技术研究与开源固件构建。刷写光猫固件或修改光模块/PON 身份参数可能导致变砖、校准数据丢失或无法注册 OLT。操作前请务必完整备份原厂闪存及 `factory` 分区，并遵守当地法规与运营商接入规范。
