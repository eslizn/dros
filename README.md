# DROS

> **语言 / Language**：**简体中文** | [English](README.en.md)

**DROS（Debian-based Router Operating System）——基于官方 Debian（`arm64`）裁剪构建的原汁原味、极简路由器与光猫（xPON ONU）操作系统。**

DROS 基于官方 Debian（Debian 12 `bookworm` 与 Debian 13 `trixie`）构建，完整保留 `glibc`、`systemd` (PID 1)、`apt`/`dpkg`、标准 `initramfs-tools` 与 `openssh-server` 生态，以 `49–55 MiB` 的防掉电单包 FIT（`.itb`）镜像提供光猫接入、硬件流表卸载、安全在线升级与一键回滚，并可与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) 无缝互刷。

> **首次登录**：建议构建时注入 `SSH_AUTHORIZED_KEYS`。否则请隔离直连，执行 `ssh -tt root@192.168.1.1`，空密码首登后立即强制改密。同一 LAN 的其他人也能抢先登录。

---

## 核心能力

- **原汁原味 Debian 体验**：零私有配置目录（无 `/etc/dros/`、无 `/etc/config/`、无 `/etc/board.json`），所有服务直接使用标准 Debian `/etc` 路径，支持在线 `apt install`，目标机零 Python。
- **10G xPON 光猫完整接入**：按板通过 `pon-airoha-xpon` 按需编入并自动启用 `airoha-pond`（OMCI/OAM 代理）与 `ponctl`，支持 `XG-PON`、`XGS-PON`、`10G-EPON`，通过内核 NVMEM 原生读取光校准参数，并可在 `/etc/airoha-pon/pon.conf` 中自定义 SN / Registration ID / LOID（纯以太网板型零 PON 耦合）。
- **线速硬件流表卸载**：基于 `nftables` `flowtable`（`flags offload`）联动 Airoha NPU PPE（有线）与 MT7916 Wi-Fi 6 WED（无线，基于官方 `openwrt/mt76` + 本地补丁集）；按板严格分流有线版与无线版 NPU 固件，避免误刷崩溃。
- **闪存友好与原子升级回滚**：只读 SquashFS（XZ ARM BCJ）+ 可写 UBIFS（`zstd`）OverlayFS，内存 `volatile` 日志与 `zram` 降低 NAND 磨损；首启自动为 U-Boot 满盘空白卷预留 `64 MiB` 暂存区，支持活体原子 `fit-sysupgrade`、一键 `fit-sysupgrade --rollback`、跨版本配置保留与 `apt-restore-packages`。
- **多版本矩阵与自动化验收**：默认追踪**最新活跃 Linux LTS（`longterm`）**（自动忽略非 LTS 的 `stable`/`mainline` 新版本，同时支持通过 `upstreams.lock.yaml` 或 CLI 灵活切换策略）；同一份 LTS 内核 `.deb` 跨 `bookworm` / `trixie` 复用，配合三层零偏移上游补丁追踪与内置 `verify qemu`（256 MiB NAND 仿真）端到端验收。

---

## 已支持设备

| 设备 ID | 型号 | SoC / 内存 / 闪存 | 有线网口 | 无线 / USB | xPON | 实测 `.itb`（`≤ 58 MiB`） |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | 无 | 是 | Bookworm `49.1 MiB` / Trixie `53.2 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | MT7916D Wi-Fi 6 + USB 3.0 | 是 | Bookworm `50.8 MiB` / Trixie `54.9 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 全千兆 | MT7916D Wi-Fi 6 + USB 3.0 | 是 | Bookworm `50.8 MiB` / Trixie `54.9 MiB` |

> 刷机前请先备份原厂全闪存与 `factory` 分区，详细步骤见 [实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)。

---

## 上游依赖与锁定版本

所有非 APT 上游仓库、源码包与固件 Blob 均集中锁定于 [upstreams.lock.yaml](upstreams.lock.yaml)（Debian 发行版定义见 `suites/*/suite.yaml`）：

| 上游标识 | 来源 / 分支 | 当前锁定版本 / Commit | 用途说明 |
| :--- | :--- | :--- | :--- |
| `linux-6.18` | [kernel.org `linux-6.18.y`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git) (`longterm`) | `6.18.71` | 主力 LTS 内核基线（默认策略 `latest-lts`，自动忽略非 LTS `stable`/`mainline`；预留 `linux-next-lts` 槽位） |
| `Debian` | [deb.debian.org](https://deb.debian.org/debian) / `security.debian.org` (`arm64`) | Debian 13 `trixie`（Stable） / Debian 12 `bookworm`（LTS） | 原生 `glibc` + `systemd` + `apt`/`dpkg` 用户态基底（`stable-and-lts`） |
| `openwrt` | [openwrt/openwrt](https://github.com/openwrt/openwrt) (`main`) | `40216cca3332`（`2026-12-28`） | 通用 6.18 补丁及基础 AN7581 SoC 补丁/DTS 直接上游（`164` 个同源补丁 + `27` 个共享 DTS；仅按需参照） |
| `ponwrt` | [pbs05/ponwrt](https://github.com/pbs05/ponwrt) (`master`) | `c2dec6dfb812`（`2026-12-22`） | `openwrt/openwrt` 之上的 PON/烽火增量层（`54` 个补丁 + `25` 个光猫 DTS 仅 `sync-ponwrt` 时按需克隆；日常构建仅按 SHA256 单文件直拉 2 个 MT7916 NPU 固件，3 个加固脚本已内化至 `packages/airoha-npu-firmware/tools/`） |
| `openwrt-pon-drivers` | [pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers) (`main`) | `bea1486fc63c`（`2026-12-19`） | 一手树外内核模块：`airoha-xpon`、`airoha-pon-frontends`（`paged-bosa` / `en7572`） |
| `openwrt-pon-userspace` | [pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace) (`main`) | `c5c145a5dd55`（`2026-12-19`） | 一手 Rust OMCI/OAM 代理 `airoha-pond`（`0.3.0`）与 CLI `ponctl`（`0.2.0`），叠加本地 5 行 `--config` 补丁 |
| `airoha-mt76` | [openwrt/mt76](https://github.com/openwrt/mt76) (`master`) | `467ae2e3f190`（`2026-10-08`） | 直接追踪官方 `openwrt/mt76` + `packages/airoha-mt76-modules/patches/` 本地 `18` 枚补丁队列（`17` 个 AN7581 MT7916 NPU/WED 补丁 + Linux 6.18 `mac80211` 兼容补丁） |
| `linux-firmware` | [kernel.org `linux-firmware.git`](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git) (`release-tag`) | `20261224` / `6569e83cfaab`（`2026-12-24`） | 按官方 `YYYYMMDD` 发版 Tag 追踪：EN7581 NPU 基础固件与 MT7916 固件（逐文件 SHA256 校验） |
| `uboot-an758x` | [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) (`main`) | `4686fb7f71d7`（`2026-12-19`） | 引导与 UBI 分区契约参照（`64 MiB` `$loadaddr` / `$verifyaddr` 刷写校验窗口，不参与构建） |

> 首次从原厂固件迁移使用的外部工具（`fiberhome-factory`、`an758x-stock2ubi`）不参与构建，详见 [07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)。可随时运行 `PYTHONPATH=tools python3 -m dros_build upstream status` 查看锁定状态，或运行 `upstream check` 探测 `kernel.org` 与上游远端更新；调整内核追踪策略见 [03. 二维版本矩阵与上游补丁追踪流水线](docs/03-upstream-and-patches.md)。

---

## 新设备接入指南

DROS 通过声明式 YAML 组合 **`targets/`（SoC BSP）+ `features/`（即插即用能力）+ `boards/`（板级档案）**。接入一台同平台新设备**无需修改构建流水线代码**。

### 即插即用能力模块（`features/`）

| Feature ID | 能力说明 |
| :--- | :--- |
| `router-core` | 原生 Debian 路由底座（`systemd-networkd`、`nftables`、`ppp`、`dnsmasq-base` 纯 DNS 转发、`WireGuard` 内核模块、`initramfs-overlay-ubi`、`fit-sysupgrade`） |
| `pon-airoha-xpon` | Airoha AN7581 xPON MAC 驱动与 Rust OMCI/OAM 用户态代理（`/etc/airoha-pon/pon.conf`，按板自动启用 `airoha-pond@line0`） |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 分页 BOSA 光前端支持 |
| `offload-airoha-ppe` | Airoha NPU PPE 有线硬件流表卸载与 `gdm1` DSA 主口策略（启用 Wi-Fi WED 时自动切换为 MT7916 专用 NPU 固件） |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C 外置 2.5GbE PHY（`gdm4` → `lan1`） |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP（`hostapd` 双频配置模板 + `openwrt/mt76`）与 NPU WED 硬件卸载 |
| `usb3-storage` | USB 3.0 主机控制器、移动存储（`ext4` / `FAT32` / `exFAT` / `NTFS3`）及 USB 网卡 / 4G-5G 共享备份 WAN 支持 |
| `voip-fxs-pcm` | 可选（默认关闭）VoIP FXS/PCM 语音能力（AN7581 ASoC PCM 模块 + `baresip-core`） |

### 接入同平台新设备的 4 个步骤

1. **同步设备树**：确认 `targets/<family>/<subtarget>/dts/` 中已有对应 `<board>.dts`（例如从 `pbs05/ponwrt` 同步并加入 DTS 编译列表）。
2. **编写 `board.yaml`**：在 `boards/<vendor>/<model>/board.yaml` 中声明板级信息（推荐通过 `inherits:` 继承公共母板，如 `fiberhome_hg5585f-ct` 实际定义）：

   ```yaml
   apiVersion: dros.io/v1alpha1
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
   PYTHONPATH=tools python3 -m dros_build validate
   PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
   ```

4. **构建镜像并运行 QEMU 验收**：

   ```bash
   PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite trixie --kernel-stream 6.18
   PYTHONPATH=tools python3 -m dros_build verify qemu \
     --image out/dros-trixie-6.18-<new_board_id>.itb \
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
| 网口命名 / L2 / L3 / VLAN / LAN DHCPv4 & RA | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| 防火墙与硬件卸载 | `nftables` | `/etc/nftables.conf`、`/etc/nftables.d/` |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DNS 缓存与转发 | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` |
| Wi-Fi 6 AP（仅 HG5585F，默认关闭） | `hostapd` (`hostapd@wlan0` / `wlan1`) | `/etc/hostapd/wlan0.conf`、`wlan1.conf`（附 `.example` 模板） |
| Airoha xPON 光口参数（OMCI / OAM） | `airoha-pond` + `ponctl` | `/etc/airoha-pon/pon.conf` |
| 跨版本升级保留白名单 | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP 软电话（可选） | `baresip-core` | `/etc/baresip/` |

### 使用 Docker 跨平台构建（Linux / macOS / WSL2）

仓库根目录提供多架构（`linux/amd64` 与 Apple Silicon / ARM64 `linux/arm64`）[Dockerfile](Dockerfile) 与一键包装脚本 [docker-build.sh](tools/docker-build.sh)，内置交叉编译工具链、Rust `stable`（适配 `Cargo.lock` v4）、`mmdebstrap`、`qemu-user-static`（`binfmt_misc`）与 `qemu-system-aarch64`。`--privileged` 仅用于在容器内执行 `mmdebstrap` `arm64` chroot 挂载与自动注册 `binfmt_misc`，脚本退出时会自动把 `out/` 等产物属主恢复为当前宿主机用户：

```bash
# 一键构建全部 6 个生产 FIT (.itb) 固件包（首次自动构建镜像）
./tools/docker-build.sh build-all

# 仅构建指定板型与发行版（可选加 DROS_VERIFY_QEMU=1 自动跑完 QEMU 验收）
DROS_BOARDS=fiberhome_hg5382a DROS_SUITES=trixie ./tools/docker-build.sh build-all

# 在容器内执行单步命令或进入交互终端
./tools/docker-build.sh python3 -m dros_build validate
./tools/docker-build.sh /bin/bash
```

也可直接调用原生 `docker` 命令（适合 CI 或不使用包装脚本的平台）：

```bash
docker build -t dros-builder:latest .
docker run --rm --privileged \
  -v "$(pwd):/workspace" \
  -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  dros-builder:latest build-all
```

### 从宿主机源码构建与校验

```bash
# 校验配置、查看已解析板卡与构建矩阵
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board list
PYTHONPATH=tools python3 -m dros_build matrix list --json

# 构建内核、用户态 .deb 与目标 FIT .itb 镜像
PYTHONPATH=tools python3 -m dros_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m dros_build build image --board fiberhome_hg5382a --suite trixie --kernel-stream 6.18

# 运行端到端 QEMU 验收（256 MiB NAND 仿真 + 自动缩容 + 升级/回滚/对账）
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

---

## 详细技术文档

完整索引见 [文档中心](docs/README.md)（[English Docs](docs/en/README.md)）：

- **上手与运维**：[07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)
- **新设备移植**：[04. 板级扩展规范与烽火双机型移植指南](docs/04-board-porting-guide.md)
- **架构与机制**：[01. 总体分层架构与原生 Debian 控制面](docs/01-architecture.md) · [02. 闪存布局、内存红线与无损裁剪规范](docs/02-storage-and-trimming.md) · [03. 二维版本矩阵与上游补丁追踪流水线](docs/03-upstream-and-patches.md) · [05. VoIP 电话口（FXS/PCM）技术路线](docs/05-voip-fxs-roadmap.md)
- **质量与验收**：[06. DROS M1 端到端验收报告](docs/06-acceptance-report.md)

---

## 致谢与免责声明

本项目上游 BSP、驱动与引导契约参考并感谢 [openwrt/openwrt](https://github.com/openwrt/openwrt)、[openwrt/mt76](https://github.com/openwrt/mt76)、[pbs05/ponwrt](https://github.com/pbs05/ponwrt)、[pbs05/openwrt-pon-drivers](https://github.com/pbs05/openwrt-pon-drivers)、[pbs05/openwrt-pon-userspace](https://github.com/pbs05/openwrt-pon-userspace)、[pbs05/mt76](https://github.com/pbs05/mt76) 与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)。

本项目仅用于技术研究与开源固件构建。刷写光猫固件或修改光模块/PON 身份参数可能导致变砖、校准数据丢失或无法注册 OLT。操作前请务必完整备份原厂闪存及 `factory` 分区，并遵守当地法规与运营商接入规范。
