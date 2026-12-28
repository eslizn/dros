# Bifrost OS

> **语言 / Language**：**简体中文** | [English](README.en.md)

**面向光猫路由一体机（xPON ONU）的原汁原味、极简精简 Debian（`arm64`）操作系统。**

Bifrost OS 基于官方 Debian（Debian 12 `bookworm` 与 Debian 13 `trixie`）构建，完整保留 `glibc`、`systemd` (PID 1)、`apt`/`dpkg`、标准 `initramfs-tools` 与 `openssh-server` 生态，以 `49–55 MiB` 的防掉电单包 FIT（`.itb`）镜像提供光猫接入、硬件流表卸载、安全在线升级与一键回滚，并可与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) 无缝互刷。

---

## 核心能力

- **原汁原味 Debian 体验**：零私有配置目录（无 `/etc/bifrost/`、无 `/etc/config/`、无 `/etc/board.json`），所有服务直接使用标准 Debian `/etc` 路径，支持在线 `apt install`，目标机零 Python。
- **10G xPON 光猫完整接入**：支持 `XG-PON`、`XGS-PON`、`10G-EPON`（`airoha-pond` OMCI/OAM 代理 + `ponctl`），通过内核 NVMEM 原生读取光校准参数，并可在 `/etc/pon/pon.conf` 中自定义 SN / Registration ID / LOID。
- **线速硬件流表卸载**：基于 `nftables` `flowtable`（`flags offload`）联动 Airoha NPU PPE（有线）与 MT7916 Wi-Fi 6 WED（无线，基于 `pbs05/mt76`）；按板严格分流有线版与无线版 NPU 固件，避免误刷崩溃。
- **闪存友好与原子升级回滚**：只读 SquashFS（XZ ARM BCJ）+ 可写 UBIFS（`zstd`）OverlayFS，内存 `volatile` 日志与 `zram` 降低 NAND 磨损；首启自动为 U-Boot 满盘空白卷预留 `64 MiB` 暂存区，支持活体原子 `fit-sysupgrade`、一键 `fit-sysupgrade --rollback`、跨版本配置保留与 `apt-restore-packages`。
- **多版本矩阵与自动化验收**：同一份 LTS 内核 `.deb` 跨 `bookworm` / `trixie` 复用，配合三层零偏移上游补丁追踪与内置 `verify qemu`（256 MiB NAND 仿真）端到端验收；内核与板级声明解耦，便于持续扩展新平台与新机型。

---

## 已支持设备

| 设备 ID | 型号 | SoC / 内存 / 闪存 | 有线网口 | 无线 / USB | xPON | 实测 `.itb`（`≤ 58 MiB`） |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | 无 | 是 | Bookworm `49.0 MiB` / Trixie `53.0 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | 是 | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 全千兆 | MT7916D Wi-Fi 6 + USB 3.0 | 是 | Bookworm `50.7 MiB` / Trixie `54.8 MiB` |

> 刷机前请先备份原厂全闪存与 `factory` 分区，详细步骤见 [实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)。

---

## 新设备接入指南

Bifrost 通过声明式 YAML 组合 **`targets/`（SoC BSP）+ `features/`（即插即用能力）+ `boards/`（板级档案）**。接入一台同平台新设备**无需修改构建流水线代码**。

### 即插即用能力模块（`features/`）

| Feature ID | 能力说明 |
| :--- | :--- |
| `router-core` | 原生 Debian 路由底座（`systemd-networkd`、`nftables`、`ppp`、`dnsmasq-base`、`initramfs-overlay-ubi`、`fit-sysupgrade`） |
| `pon-airoha-xpon` | Airoha AN7581 xPON MAC 驱动与 Rust OMCI/OAM 用户态代理（`/etc/pon/pon.conf`） |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 分页 BOSA 光前端支持 |
| `offload-airoha-ppe` | Airoha NPU PPE 有线硬件流表卸载（启用 Wi-Fi WED 时自动切换为 MT7916 专用 NPU 固件） |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C 外置 2.5GbE PHY（`gdm4` → `lan1`） |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP（`hostapd` + `pbs05/mt76`）与 NPU WED 硬件卸载 |
| `usb3-storage` | USB 3.0 主机控制器与移动存储支持 |
| `voip-fxs-pcm` | 可选（默认关闭）VoIP FXS/PCM 语音能力（AN7581 ASoC PCM 模块 + `baresip-core`） |

### 接入同平台新设备的 4 个步骤

1. **同步设备树**：确认 `targets/<family>/<subtarget>/dts/` 中已有对应 `<board>.dts`（例如从 `pbs05/ponwrt` 同步并加入 DTS 编译列表）。
2. **编写 `board.yaml`**：在 `boards/<vendor>/<model>/board.yaml` 中声明板级信息（推荐通过 `inherits:` 继承公共母板，如 `fiberhome_hg5585f-ct` 实际定义）：

   ```yaml
   apiVersion: bifrost.io/v1alpha1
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

3. **登记矩阵并校验**：在 `matrix.yaml` 中添加新设备 ID 后运行：

   ```bash
   PYTHONPATH=tools python3 -m bifrost_build validate
   PYTHONPATH=tools python3 -m bifrost_build board show <new_board_id>
   ```

4. **构建镜像并运行 QEMU 验收**：

   ```bash
   PYTHONPATH=tools python3 -m bifrost_build build image --board <new_board_id> --suite trixie --kernel-stream 6.18
   PYTHONPATH=tools python3 -m bifrost_build verify qemu \
     --image out/bifrost-trixie-6.18-<new_board_id>.itb \
     --kernel build/kernel/artifacts/Image \
     --json
   ```

> **接入全新 SoC 平台**（如 `AN7583`、`RTL9617C`）：在 `targets/<family>/<subtarget>/` 添加 `target.yaml`、`kconfig/base.config`、`dts/` 与补丁目录，并在 `upstreams.lock.yaml` 登记上游源码即可复用同一套流程。完整规范见 [04. 板级扩展规范与移植指南](docs/04-board-porting-guide.md)。

---

## 快速开始

### 刷机与常用配置入口

- **刷机与运维**：完整步骤（原厂备份、`factory` 转换、`uboot-an758x` Web 恢复页刷入、在线升级与 `--rollback`）见 [07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)。
- **标准 Debian 配置路径**：

| 业务域 | 组件 | 配置文件路径 |
| :--- | :--- | :--- |
| 网口命名 / L2 / L3 / VLAN | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| 防火墙与硬件卸载 | `nftables` | `/etc/nftables.conf` |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DHCPv4 / DNS | `dnsmasq-base` | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` |
| Wi-Fi 6 AP（仅 HG5585F） | `hostapd` | `/etc/hostapd/hostapd.conf` |
| xPON 光口参数（OMCI / OAM） | `airoha-pond` + `ponctl` | `/etc/pon/pon.conf` |
| 跨版本升级保留白名单 | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP 软电话（可选） | `baresip-core` | `/etc/baresip/` |

### 从源码构建与校验

```bash
# 校验配置、查看已解析板卡与构建矩阵
PYTHONPATH=tools python3 -m bifrost_build validate
PYTHONPATH=tools python3 -m bifrost_build board list
PYTHONPATH=tools python3 -m bifrost_build matrix list --json

# 构建内核、用户态 .deb 与目标 FIT .itb 镜像
PYTHONPATH=tools python3 -m bifrost_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m bifrost_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m bifrost_build build image --board fiberhome_hg5382a --suite trixie --kernel-stream 6.18

# 运行端到端 QEMU 验收（256 MiB NAND 仿真 + 自动缩容 + 升级/回滚/对账）
PYTHONPATH=tools python3 -m bifrost_build verify qemu \
  --image out/bifrost-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

---

## 详细技术文档

完整索引见 [文档中心](docs/README.md)（[English Docs](docs/en/README.md)）：

- **上手与运维**：[07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)
- **新设备移植**：[04. 板级扩展规范与烽火双机型移植指南](docs/04-board-porting-guide.md)
- **架构与机制**：[01. 总体分层架构与原生 Debian 控制面](docs/01-architecture.md) · [02. 闪存布局、内存红线与无损裁剪规范](docs/02-storage-and-trimming.md) · [03. 二维版本矩阵与上游补丁追踪流水线](docs/03-upstream-and-patches.md) · [05. VoIP 电话口（FXS/PCM）技术路线](docs/05-voip-fxs-roadmap.md)
- **质量与验收**：[06. Bifrost OS M1 端到端验收报告](docs/06-acceptance-report.md)

---

## 致谢与免责声明

本项目上游 BSP、驱动与引导契约参考并感谢 [pbs05/ponwrt](https://github.com/pbs05/ponwrt)、[pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers)、[pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace)、[pbs05/mt76](https://github.com/pbs05/mt76) 与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)。

本项目仅用于技术研究与开源固件构建。刷写光猫固件或修改光模块/PON 身份参数可能导致变砖、校准数据丢失或无法注册 OLT。操作前请务必完整备份原厂闪存及 `factory` 分区，并遵守当地法规与运营商接入规范。
