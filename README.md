<div align="center">

# DROS

**Debian-based Router Operating System**

原汁原味的 Debian（`arm64`）路由器与 10G xPON 光猫操作系统

[![Debian](https://img.shields.io/badge/Debian-12%20Bookworm-A81D33?style=flat-square&logo=debian&logoColor=white)](suites/)
[![Linux LTS](https://img.shields.io/badge/Linux%20LTS-6.18.71-FCC624?style=flat-square&logo=linux&logoColor=black)](upstreams.lock.yaml)
[![Arch](https://img.shields.io/badge/Arch-ARM64-0091BD?style=flat-square&logo=arm&logoColor=white)](#已支持设备)
[![FIT Image](https://img.shields.io/badge/FIT%20Image-48--51%20MiB%20(%E2%89%A458%20MiB)-2EA44F?style=flat-square)](#已支持设备)
[![Target Python](https://img.shields.io/badge/Target%20Python-Zero-3776AB?style=flat-square)](#核心特性)
[![Bootloader](https://img.shields.io/badge/Bootloader-uboot--an758x-555555?style=flat-square)](https://github.com/pbs05/uboot-an758x)

**简体中文** · [English](README.en.md)

[核心特性](#核心特性) · [已支持设备](#已支持设备) · [架构一览](#架构一览) · [快速开始](#快速开始) · [新设备接入](#新设备接入) · [上游依赖](#上游依赖与锁定版本) · [文档中心](#文档中心)

</div>

---

DROS 基于官方 Debian 12（`bookworm` LTS）裁剪构建，完整保留 `glibc`、`systemd`（PID 1）、`apt`/`dpkg`、标准 `initramfs-tools` 与 `openssh-server` 生态。系统封装为 `48–51 MiB` 的防掉电单包 External-Data FIT（`.itb`）镜像，开箱提供 10G xPON 光猫接入、硬件流表卸载、全载荷校验在线升级与一键原子回滚，并与 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) 无缝互刷。

> [!IMPORTANT]
> **首次登录安全提示**：推荐在构建时通过环境变量注入 `SSH_AUTHORIZED_KEYS`。否则请使用隔离网线直连设备并执行 `ssh -tt root@192.168.1.1`——初始 `root` 密码为空，首登后立即强制改密；同一 LAN 内的其他设备也可能抢先接管首次登录。

---

## 核心特性

| 维度 | 能力与设计亮点 |
| :--- | :--- |
| **原汁原味 Debian** | 零私有配置目录（无 `/etc/dros/`、`/etc/config/`、`/etc/board.json`），所有服务直用标准 Debian `/etc` 路径；支持在线 `apt install`，目标固件零 Python。 |
| **通用纯 C11 10G xPON 接入** | 拆分为通用 `pon-core`（纯 C11 `pon-userspace`：`pond` + `ponctl`，支持 `XG-PON` / `XGS-PON` / `10G-EPON`，零 Rust/Cargo）与硬件适配 `pon-airoha-xpon`（`requires: [pon-core]`，内化 GPL-2.0 `airoha-pon-modules`）；使用标准 INI `/etc/pon/pon.conf` 与三级身份默认值推导，纯以太网板型零 PON 耦合。 |
| **线速硬件流表卸载** | `nftables` `flowtable`（`flags offload`）联动 Airoha NPU PPE（有线）与 MT7916 Wi-Fi 6 WED（无线，基于官方 `openwrt/mt76` + 18 枚本地补丁）；按板严格分流有线版与无线版 NPU 固件，避免误刷崩溃。 |
| **闪存友好与原子升级回滚** | `48–51 MiB` External-Data FIT `.itb`（主线 `ubiblock` + 只读 SquashFS XZ ARM BCJ）搭配 `UBIFS zstd` OverlayFS、内存 `volatile` 日志与 `zram` 降低 NAND 磨损；首启自动预留 `64 MiB` 暂存区，支持全载荷 SHA-256 回读校验的活体 `fit-sysupgrade`、一键 `--rollback`、跨版本配置保留与 `apt-restore-packages`。 |
| **开箱即用路由与安全默认** | `systemd-networkd` 接管 LAN DHCPv4 与 IPv6 RA，`dnsmasq-base` 仅监听 `br-lan` / `lo` 53 端口提供 DNS 缓存转发并自动同步上游 DNS；内置模块化 `WireGuard`、USB 网卡 / 4G-5G 共享备份 WAN 与 `FAT`/`exFAT`/`NTFS3`；Wi-Fi 6 默认关闭射频并附双频 `hostapd` 模板。 |
| **LTS 内核矩阵与自动化验收** | 基于 Debian 12 `bookworm`，默认追踪**最新活跃 Linux LTS（`longterm`）**（自动忽略非 LTS `stable`/`mainline`），同一份 LTS 内核 `.deb` 跨同平台全部板型复用；三层零偏移补丁队列配合内置 `verify qemu`（`256 MiB nandsim`）与宿主机 ASan/UBSan C11 测试全链路自动验收。 |

---

## 已支持设备

| 设备 ID | 型号 | SoC / 内存 / 闪存 | 有线网口 | Wi-Fi 6 / USB 3.0 | xPON | 实测 `.itb`（`≤ 58 MiB`） |
| :--- | :--- | :--- | :--- | :---: | :---: | :--- |
| `fiberhome_hg5382a` | FiberHome HG5382A | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | — | ✅ | Bookworm `48.21 MiB` |
| `fiberhome_hg5585f-ct` | FiberHome HG5585F (CT) | AN7581 / 512M / 256M PNAND | `lan1` 2.5G + `lan2..4` 1G | ✅ MT7916D + USB 3.0 | ✅ | Bookworm `50.73 MiB` |
| `fiberhome_hg5585f-cu` | FiberHome HG5585F (CU) | AN7581 / 512M / 256M PNAND | `lan1..4` 全千兆 | ✅ MT7916D + USB 3.0 | ✅ | Bookworm `50.73 MiB` |

> [!TIP]
> 刷机前请务必完整备份原厂全闪存与 `factory` 分区。详细步骤（原厂转换、`uboot-an758x` Web 恢复页刷入、升级与回滚）见 [07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md)。

---

## 架构一览

```mermaid
flowchart LR
    T["targets/ (SoC BSP)"] --> B["dros_build 流水线"]
    F["features/ (即插即用能力)"] --> B
    P["boards/ (板级档案 YAML)"] --> B
    S["suites/ (Debian 12 bookworm)"] --> B
    B --> FIT["单包 FIT .itb (48-51 MiB): Image.gz + DTB + initramfs + SquashFS"]
    FIT --> Q["verify qemu (256 MiB nandsim)"]
    FIT --> U["uboot-an758x (ubi0:fit 原子切换)"]
```

### 标准 Debian FHS 配置入口

| 业务域 | 组件 | 配置文件路径 |
| :--- | :--- | :--- |
| 网口命名 / L2 / L3 / VLAN / LAN DHCPv4 & RA | `systemd-udevd` + `systemd-networkd` | `/etc/systemd/network/` |
| 防火墙与硬件卸载 | `nftables` | `/etc/nftables.conf`、`/etc/nftables.d/` |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/` |
| LAN DNS 缓存与转发 | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` |
| Wi-Fi 6 AP（仅 HG5585F，默认关闭） | `hostapd` (`hostapd@wlan0` / `wlan1`) | `/etc/hostapd/wlan0.conf`、`wlan1.conf`（附 `.example` 模板） |
| 通用 xPON 协议代理与光口参数（OMCI / OAM） | `pond` + `ponctl`（`pondctl` 软链） | `/etc/pon/pon.conf`（标准 INI） |
| 跨版本升级保留白名单 | `fit-sysupgrade` / `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` |
| VoIP 软电话（可选） | `baresip-core` | `/etc/baresip/` |

---

## 快速开始

### Docker 跨平台构建（Linux / macOS / WSL2）

仓库内置多架构 [Dockerfile](Dockerfile)（同时支持 `linux/amd64` 与 Apple Silicon `linux/arm64`）与包装脚本 [docker-build.sh](tools/docker-build.sh)，仅依赖纯 C 交叉编译工具链（`gcc-aarch64-linux-gnu`，**零 Rust/Cargo 与 `g++` 依赖**）、`mmdebstrap`、`qemu-user-static`（`binfmt_misc`）与 `qemu-system-aarch64`。`--privileged` 仅用于容器内 `arm64` chroot 挂载与自动注册 `binfmt_misc`，退出时自动恢复 `out/` 等产物属主：

```bash
# 一键构建全部 3 个生产 FIT (.itb) 固件包（首次自动构建镜像）
./tools/docker-build.sh build-all

# 仅构建指定板型与发行版（可选加 DROS_VERIFY_QEMU=1 自动跑完 QEMU 验收）
DROS_BOARDS=fiberhome_hg5382a DROS_SUITES=bookworm ./tools/docker-build.sh build-all

# 在容器内执行单步命令或进入交互终端
./tools/docker-build.sh python3 -m dros_build validate
./tools/docker-build.sh /bin/bash
```

> [!TIP]
> **macOS（Apple Silicon & Intel）构建建议**：macOS 默认 APFS 大小写不敏感，解压 Linux 内核源码可能发生同名大小写文件冲突，且跨 VirtioFS 执行 `mmdebstrap` 较慢。推荐将 `/workspace/build` 挂载到 Docker Linux 命名卷（`ext4`，区分大小写且原生 POSIX 权限），成品仍直接落盘至当前目录的 `out/`：
>
> ```bash
> docker build -t dros-builder:latest .
> docker run --rm --privileged \
>   -v "$(pwd):/workspace" \
>   -v dros-build-cache:/workspace/build \
>   -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
>   dros-builder:latest build-all
> ```

<details>
<summary><b>展开查看：从 Linux 宿主机源码直接构建与校验</b></summary>

```bash
# 校验配置、查看已解析板卡与构建矩阵
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board list
PYTHONPATH=tools python3 -m dros_build matrix list --json

# 构建内核、纯 C11 用户态 .deb 与目标 FIT .itb 镜像
PYTHONPATH=tools python3 -m dros_build build kernel --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build build packages --out-dir build/debs/userspace
PYTHONPATH=tools python3 -m dros_build build image --board fiberhome_hg5382a --suite bookworm --kernel-stream 6.18

# 运行宿主机 C11 ASan/UBSan 单测与端到端 QEMU 验收
make -C packages/pon-userspace test-asan
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

</details>

### 自动发行流水线（GitHub Release）

推送 `v*` 标签或手动触发 [`.github/workflows/release.yml`](.github/workflows/release.yml) 即可自动执行 **Gate 1–4 全链路构建与 QEMU 验收**，自动解析 Debian 点版本与锁定内核版本生成复合版本号（有版本：`v0.1.0-deb12.15-k6.18.71`；无版本：`latest-deb12.15-k6.18.71`，复用单个滚动 `latest` Tag），并发布带完整版本号的 3 个 `dros-<version>-<board>.itb` 固件、`dros-debs-<version>-arm64.tar.gz`、`release-manifest.json` 与 `SHA256SUMS`：

```bash
# 查看当前复合版本号（不传 --version 时输出 latest-deb<deb>-k<kern>）
PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0
PYTHONPATH=tools python3 -m dros_build release tag

# 推送完整复合 Tag（校验上游版本）或简短 Tag（CI 自动扩写复合 Tag 并清理远端临时简短 Tag）
git tag v0.1.0 && git push origin v0.1.0

# 本地汇总已构建产物并校验完整性（同 CI publish-release 逻辑）
LABEL="$(PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0)"
PYTHONPATH=tools python3 -m dros_build release prepare \
  --tag "$LABEL" --version-label "$LABEL" --images-dir out \
  --kernel-deb-dir build/debs/kernel \
  --userspace-deb-dir build/debs/userspace \
  --out-dir release-out
(cd release-out && sha256sum -c SHA256SUMS)
```

---

## 新设备接入

DROS 通过声明式 YAML 组合 **`targets/`（SoC BSP）+ `features/`（即插即用能力，支持 `requires:` 拓扑依赖展开）+ `boards/`（板级档案）**。接入一台同平台新设备**无需修改构建流水线代码**。

### 即插即用能力模块（`features/`）

| Feature ID | 能力说明 |
| :--- | :--- |
| `router-core` | 原生 Debian 路由底座（`systemd-networkd`、`nftables`、`ppp`、`dnsmasq-base` 纯 DNS 转发、`WireGuard` 内核模块、`initramfs-overlay-ubi`、`fit-sysupgrade`） |
| `pon-core` | 通用纯 C11 PON 用户态栈（`pon-userspace`：`pond` + `ponctl`，`/etc/pon/pon.conf`，`pond@line0.service`，`20-pon0.network`，`10-pon0.nft`） |
| `pon-airoha-xpon` | Airoha AN7581 xPON 硬件适配层（`requires: [pon-core]`，内化 GPL-2.0 `airoha-pon-modules` 与 `10-pon0-gdm2.link`） |
| `pon-frontend-paged-bosa` | GN28L95 / UX3363 分页 BOSA 光前端支持 |
| `offload-airoha-ppe` | Airoha NPU PPE 有线硬件流表卸载与 `gdm1` DSA 主口策略（启用 Wi-Fi WED 时自动切换为内化 MT7916 专用 NPU 固件） |
| `phy-maxlinear-gpy211` | MaxLinear GPY211C 外置 2.5GbE PHY（`gdm4` → `lan1`） |
| `wifi-mt7916-wed` | MediaTek MT7916D Wi-Fi 6 AP（`hostapd` 双频配置模板 + `openwrt/mt76`）与 NPU WED 硬件卸载 |
| `usb3-storage` | USB 3.0 主机控制器、移动存储（`ext4` / `FAT32` / `exFAT` / `NTFS3`）及 USB 网卡 / 4G-5G 共享备份 WAN 支持 |
| `voip-fxs-pcm` | 可选（默认关闭）VoIP FXS/PCM 语音能力（AN7581 ASoC PCM 模块 + `baresip-core`） |

### 接入同平台新设备的 4 个步骤

1. **同步设备树**：确认 `targets/<family>/<subtarget>/dts/` 中已有对应 `<board>.dts`（共享 DTS 可经 `upstream sync-openwrt` 从 `openwrt/openwrt` 同步，内化清单见 `dts/internalized-dts.txt`）。
2. **编写 `board.yaml`**：在 `boards/<vendor>/<model>/board.yaml` 中声明板级信息（推荐通过 `inherits:` 继承公共母板）。
3. **登记矩阵并校验**：在 `matrix.yaml` 中添加新设备 ID 后运行 `validate` 与 `board show <new_board_id>`。
4. **构建镜像并运行 QEMU 验收**：运行 `build image` 与 `verify qemu --json` 通过自动化门禁。

<details>
<summary><b>展开查看：<code>boards/fiberhome/hg5585f-ct/board.yaml</code> 示例与校验命令</b></summary>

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

```bash
PYTHONPATH=tools python3 -m dros_build validate
PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite bookworm --kernel-stream 6.18
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-<new_board_id>.itb \
  --kernel build/kernel/artifacts/Image \
  --json
```

</details>

> [!NOTE]
> **接入全新 SoC 平台**（如 `AN7583`、`RTL9617C`）：在 `targets/<family>/<subtarget>/` 添加 `target.yaml`、`kconfig/base.config`、`dts/` 与补丁目录，在 `packages/pon-userspace/src/hal/` 实现 `struct pon_hal_ops` 后端（`pon_hal_ops_t`）并新增平台 Feature（`requires: [pon-core]`），即可复用同一套通用 `pond` 与 `ponctl`。完整规范见 [04. 板级扩展规范与移植指南](docs/04-board-porting-guide.md)。

---

## 上游依赖与锁定版本

所有外部上游仓库、源码包与固件 Blob 均直接指向官方上游并集中锁定于 [upstreams.lock.yaml](upstreams.lock.yaml)（Debian 发行版定义见 `suites/*/suite.yaml`）：

| 上游标识 | 来源 / 分支 | 锁定版本 / Commit | 用途说明 |
| :--- | :--- | :--- | :--- |
| `linux-6.18` | [kernel.org `linux-6.18.y`](https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git) (`longterm`) | `6.18.71` | 主力 LTS 内核基线（默认 `latest-lts`，忽略非 LTS `stable`/`mainline`；预留 `linux-next-lts`） |
| `Debian` | [deb.debian.org](https://deb.debian.org/debian) / `security.debian.org` (`arm64`) | Debian 12 `bookworm` | 原生 `glibc` + `systemd` + `apt`/`dpkg` 用户态基底（`lts`） |
| `openwrt` | [openwrt/openwrt](https://github.com/openwrt/openwrt) (`main`) | `40216cca3332`（`2026-12-28`） | 通用 6.18 补丁与基础 AN7581 SoC 补丁/DTS 直接上游（`44` 通用 + `153` Airoha 补丁，`6` 共享 DTS） |
| `airoha-mt76` | [openwrt/mt76](https://github.com/openwrt/mt76) (`master`) | `467ae2e3f190`（`2026-10-08`） | 官方 `openwrt/mt76` + 本地 `18` 枚补丁（`17` 个 MT7916 NPU/WED + 6.18 `mac80211` 兼容） |
| `linux-firmware` | [kernel.org `linux-firmware.git`](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git) (`release-tag`) | `20261224` / `6569e83cfaab` | 按 `YYYYMMDD` 发版 Tag 追踪：EN7581 NPU 基础固件与 MT7916 固件（逐文件 SHA256 校验） |
| `uboot-an758x` | [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x) (`main`) | `4686fb7f71d7`（`2026-12-19`） | 引导与 UBI 分区契约参照（`64 MiB` `$loadaddr` / `$verifyaddr` 窗口，不参与构建） |

### 仓内内化组件（零第三方派生仓构建依赖）

原分散于外部派生仓库的 PON 驱动、NPU 固件与补丁已完整内化至主仓（纯 C11 用户态协议栈亦已仓内重写），日常构建不再拉取任何非官方派生仓：

| 仓内路径 | 许可 / 来源标记 | 内容说明 |
| :--- | :--- | :--- |
| `packages/pon-userspace/` | ISO C11 自研（零 Rust/Cargo） | 通用 `pond` + `ponctl`（`pondctl` 软链）、自包含 AES-128-CMAC、OMCI/OAM 协议栈与 `pon_hal_ops_t` HAL |
| `packages/airoha-pon-modules/` | `GPL-2.0-only`（见 `ORIGIN.md`） | `airoha-pon-frontends`、`airoha-xpon` 源码及 EN7572 光学固件 `A60993.elf.{pm,dm}` |
| `packages/airoha-npu-firmware/{blobs,tools}/` | SHA-256 锁定 | MT7916 NPU 原始 Blob（`en7581_MT7916_npu_{data,rv32}.bin`）及 3 个 RV32 TDMA 加固脚本 |
| `targets/airoha/an7581/` | `X-Upstream-Source: dros/airoha-pon` | `95` 枚 PON/烽火/AN7581 补丁（`00`: `35`，`10`: `60`）、`31` 个内化 DTS（`dts/internalized-dts.txt`）及 `2` 枚 `20-custom` 补丁 |

> 首次原厂迁移工具（`fiberhome-factory`、`an758x-stock2ubi`）不参与构建，详见 [07. 实机刷机与运维指南](docs/07-flashing-and-operations.md)。运行 `PYTHONPATH=tools python3 -m dros_build upstream status` 查看锁定状态，`upstream check` 探测上游更新；策略调整见 [03. 上游补丁追踪流水线](docs/03-upstream-and-patches.md)。

---

## 文档中心

完整索引见 [文档中心](docs/README.md)（[English Docs](docs/en/README.md)）：

| 类别 | 文档 | 内容覆盖 |
| :--- | :--- | :--- |
| **上手与运维** | [07. 实机刷机、日常运维与故障回滚指南](docs/07-flashing-and-operations.md) | 原厂备份、`factory` 转换、Web 恢复刷机、`/etc/pon/pon.conf` 与 `--rollback` |
| **新设备移植** | [04. 板级扩展规范与烽火双机型移植指南](docs/04-board-porting-guide.md) | `board.yaml`、`features/`、`pon_hal_ops_t` 新 SoC 接入 SOP |
| **架构设计** | [01. 总体分层架构与原生 Debian 控制面](docs/01-architecture.md) | 控制面、纯 C11 通用 PON 服务、数据面、硬件卸载闭环与运行时加固 |
| **存储与裁剪** | [02. 闪存布局、内存红线与无损裁剪规范](docs/02-storage-and-trimming.md) | 256M NAND UBI 分区、双内存窗口红线与体积裁剪策略 |
| **流水线与补丁** | [03. 二维版本矩阵与上游补丁追踪流水线](docs/03-upstream-and-patches.md) | `latest-lts` 追踪策略、直连 `openwrt/openwrt` 三层零偏移补丁队列与同步机制 |
| **语音预研** | [05. VoIP 电话口（FXS/PCM）技术路线](docs/05-voip-fxs-roadmap.md) | AN7581 PCM 驱动、SLIC 探测与 `baresip-core` 集成路线 |
| **质量与验收** | [06. DROS M1 端到端验收报告](docs/06-acceptance-report.md) | 全部生产镜像大小、FHS 审计与 QEMU 实测结果 |

---

## 致谢与免责声明

本项目上游 BSP、驱动与引导契约参考并感谢 [openwrt/openwrt](https://github.com/openwrt/openwrt)、[openwrt/mt76](https://github.com/openwrt/mt76)、[pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)，以及历史上提供 AN7581 xPON 内核驱动与参考实现的开源社区工作（内化溯源记录见 `packages/airoha-pon-modules/ORIGIN.md`）。

> [!WARNING]
> 本项目仅用于技术研究与开源固件构建。刷写光猫固件或修改光模块/PON 身份参数可能导致变砖、校准数据丢失或无法注册 OLT。操作前请务必完整备份原厂闪存及 `factory` 分区，并遵守当地法规与运营商接入规范。
