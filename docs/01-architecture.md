# 01. 总体分层架构与原生 Debian 控制面

> **语言 / Language**：**简体中文** | [English](en/01-architecture.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 设计目标与核心约束

DROS（Debian-based Router Operating System，基于 Debian 的路由器操作系统）面向内置光猫（xPON）与千兆/2.5G 交换架构的 ARM64 路由器设备（首期覆盖 FiberHome `HG5382A`、`HG5585F-CT`、`HG5585F-CU`），核心目标是在**不魔改 Debian 核心体验**的前提下，达成小体积、高转发性能、掉电安全以及可追踪上游演进的工程体系。

### 1.1 五大架构不变量

1. **纯正 Debian 用户态（`arm64`）**：保留完整的 `glibc`、`systemd` (PID 1)、`apt`/`dpkg`、标准 `initramfs-tools` 与 `openssh-server`。
2. **零私有配置目录、零二次配置劫持**：严禁引入 `/etc/dros/` 或 OpenWrt 风格的 `/etc/config/`、`/etc/board.json`。所有子系统直接读取标准 Debian FHS 配置文件，不做类 Netplan 的二次覆盖层。
3. **目标机零 Python、单一职责工具**：宿主机/CI 流水线（`tools/`）使用 Python 3.12 编排构建与补丁追踪；路由器固件内不安装 Python，仅包含标准 POSIX `sh` 脚本、`systemd` 单元与纯 ISO C11 二进制（`pond`/`ponctl`，零 Rust/Cargo 依赖），不设计大而全的私有管家 CLI。
4. **纯主线 FIT SquashFS 挂载**：借助主线内核 `CONFIG_MTD_UBI_BLOCK=y` 与 `loop` 设备偏移映射，彻底砍掉 OpenWrt 树外 `fitblk.c` 内核补丁。
5. **100% 兼容 `pbs05/uboot-an758x` 引导契约**：产出可直接通过 `uboot-an758x` Web 恢复页与 `ubiupdatevol` 互刷的单包 FIT（`.itb`）镜像，严格保护 `bl2`、`fip`、`ubootenv*`、`factory` 分区与卷。

---

## 2. 四层正交解耦模型

为支持从首期 `Airoha AN7581` 平滑扩展到 `AN7583`、`Realtek RTL9617C` 或其他 ARM64 路由平台，仓库配置严格划分为四层：

```text
+---------------------------------------------------------------------------------+
| Layer 4: Debian Suite (suites/)                                                 |
|   - common/: 全局 APT 无弱依赖、压缩索引、dpkg 文档排除、内核锁定、volatile 日志 |
|   - bookworm/ (Debian 12): 发行版源、包名映射与兼容性配置                        |
+---------------------------------------------------------------------------------+
| Layer 3: Feature Capabilities (features/)  [支持 requires: 拓扑依赖展开]        |
|   - router-core, pon-core, pon-airoha-xpon, pon-frontend-paged-bosa             |
|   - offload-airoha-ppe, phy-maxlinear-gpy211, wifi-mt7916-wed, usb3-storage     |
|   - voip-fxs-pcm                                                                |
|   - 每个 Feature 封装: Kconfig 片段 + .deb 包单 + 互斥/依赖 + /etc 原生模板     |
+---------------------------------------------------------------------------------+
| Layer 2: Board Profiles (boards/)                                               |
|   - 纯 YAML 声明，支持 inherits 变体继承 (如 hg5585f-common -> ct / cu)         |
|   - 声明 LoadAddr、DTB、闪存几何、NVMEM factory 卷布局、网口拓扑与 capabilities  |
+---------------------------------------------------------------------------------+
| Layer 1: Target / SoC BSP (targets/)                                            |
|   - airoha/an7581: 基础 Kconfig、设备树 (dts/)、多内核三层补丁队列               |
+---------------------------------------------------------------------------------+
```

**构建组装策略（Per-Board Rootfs）**：
- 内核与树外模块（`linux-image-*.deb`、`airoha-pon-modules-*.deb`、`airoha-mt76-modules-*.deb`）按 `Target × Kernel Stream` 编译一次，在同平台全部板型间复用（并保留多发行版扩展能力）；
- 根文件系统（Rootfs）严格按 **`Board × Suite`** 独立组装：例如 `HG5382A` 不包含 `hostapd`、`mt76` 模块及 USB 栈，体积最优且零冗余；
- NPU 固件通过 `Provides/Conflicts: airoha-npu-firmware` 强制互斥，避免纯有线板误装 MT7916 WED 固件导致 NPU 启动失败。

---

## 3. 启动链路：标准 Debian `initramfs-tools` + 主线 `ubiblock`

`uboot-an758x` 的 Web 恢复实现（`net/lwip/httpd.c`）在写入临时卷 `fit.new` 前会先删除既有 `rootfs_data`（清空用户数据），校验通过后重命名为 `fit` 卷，并在开机时执行 `ubi read $loadaddr fit && bootm $loadaddr`，同时自动确保 `rootfs_data` 动态卷存在（首次创建时会占满全部剩余空间）。

DROS 完全复用该契约，同时以标准 Debian `initramfs-tools` 取代 OpenWrt 定制的早期 `fitblk` 内核挂载：

```text
BootROM -> BL2 (mtd0) -> BL31 + uboot-an758x (ubi:fip)
  │
  ├── bootcmd: ubi part ubi && ubi read 0x90000000 fit && iminfo && bootm
  ▼
Linux Kernel (Image.gz + board .dtb)
  │ 内置: CONFIG_MTD_NAND_ECC_SW/HW, CONFIG_MTD_UBI=y, CONFIG_MTD_UBI_BLOCK=y,
  │       CONFIG_BLK_DEV_LOOP=y, CONFIG_SQUASHFS_XZ=y, CONFIG_UBIFS_FS_ZSTD=y,
  │       CONFIG_OVERLAY_FS=y
  ▼
Debian initramfs.cpio.xz (/init -> scripts/local-bottom/overlay-ubi)
  │ 1. 定位 ubi0 的 fit 卷编号并执行 ubiblock --create 生成只读块设备 /dev/ubiblock0_<vol>
  │ 2. dd 提取 FIT 前 256 KiB 头部至 /run/fit.hdr
  │ 3. fdtget 解析 /images/rootfs 的 data-position 与 data-size (按 4096B 对齐)
  │ 4. losetup -r -o "$OFFSET" --sizelimit "$SIZE" 绑定 /dev/loop0 并挂载 SquashFS 为 lowerdir
  │ 5. 挂载 ubi0:rootfs_data (UBIFS, compr=zstd) 至 /run/overlay；若剩余未分配 LEB 不足 64 MiB
  │    且卷为空（主线 fs/ubifs/sb.c 刚自动格式化的 U-Boot 满盘卷）或存在 .factory-reset，
  │    自动卸载并按预留 64 MiB 原子升级暂存区重建 rootfs_data（全程 udevadm settle + 重试）
  │ 6. 校验 /etc/image-id 与 upper/.base-image-id (跨版本升级安全清理/保留配置，见 02 文档)
  │ 7. 检测恢复出厂标志 (/run/overlay/.factory-reset 或按需重置)
  │ 8. 挂载 overlayfs (lowerdir=/run/rom, upperdir=/run/overlay/upper, workdir=/run/overlay/work) 至 ${rootmnt}
  ▼
Debian run-init -> /sbin/init (/lib/systemd/systemd, PID 1)
```

> **为什么放弃 `fitblk` 补丁？** `fitblk.c` 是 OpenWrt 的非主线块驱动。既然已选定保留标准 Debian `initramfs-tools`，使用主线自带的 `ubiblock` + `fdtget` + `losetup -r -o` 可以在零内核补丁前提下达到完全一致的零拷贝只读挂载效果，后续追踪新内核 LTS 时块设备层维护成本为零。

> **在线升级与回滚**：`fit-sysupgrade` 会将新镜像写入临时卷 `fit.new`，并在 `udevadm settle` + 重试保护下执行 `ubirename /dev/ubi0 fit fit.old fit.new fit` 原子切换；异常时可直接执行 `fit-sysupgrade --rollback`（校验 `fit.old` 头部后原子互换 `fit`/`fit.old`）秒级回退。

---

## 4. 原生 Debian FHS 控制面设计

### 4.1 业务组件与 FHS 路径表

| 业务域 | 选用软件 | 标准配置路径 | 设计要点 |
| :--- | :--- | :--- | :--- |
| 网口固定命名 | `systemd-udevd` + DSA | `/etc/systemd/network/1*.link` | `lan2..4` 由 DTS `label` 原生命名；`gdm1`（`offload-airoha-ppe`）、`pon0`（`pon-airoha-xpon`）、`lan1`（`phy-maxlinear-gpy211`）按 Feature 解耦匹配 `OF_FULLNAME`，`wlan*` 匹配 `Type=wlan`，全部锁定 `MACAddressPolicy=none` |
| 桥接 / IP / VLAN / LAN DHCPv4 & RA / PD | `systemd-networkd` | `/etc/systemd/network/*.{netdev,network}` | `br-lan` 强制 `MACAddressPolicy=none`，默认启用 `DHCPServer=yes`、`IPv6SendRA=yes` 与 `DHCPPrefixDelegation=yes`（下发路由器自身 DNS）；预置 `30-ppp-ipv6.network` 自动在 `ppp*` 获取 IPv6 RA + DHCPv6-PD；`20-pon0.network` 及 VLAN `.example` 归属 `pon-core` |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/provider`（预置 `.example`） | 内置 `ppp@.service`（`pon-core` 通过 drop-in 排序于 `pond@line0.service` 之后），兼容 `pon`/`poff` 与 `usepeerdns` + `+ipv6` |
| 防火墙与硬件加速 | `nftables` | `/etc/nftables.conf`、`/etc/nftables.d/*.nft` | `flowtable` 开启 `flags offload` 驱动 NPU PPE/WED；`pon0` 通过 `pon-core` 的 `10-pon0.nft` 按需注入，内置 PPPoE TCP MSS 钳制与 DHCPv6 入站放行（`ip6 daddr fe80::/10`） |
| LAN DNS 缓存转发 | `dnsmasq-base` (`dnsmasq.service`) | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` | 仅监听 `br-lan`/`lo` 53 端口提供 DNS 缓存转发（禁用 DHCP），`networkd-resolvconf` 在活跃 `.pppd-backup.*` 期间避让 PPPoE DNS 并在 `ip-down` 后自动回填，禁用 `systemd-resolved` |
| Wi-Fi 6 AP（HG5585F） | `hostapd` (`hostapd@wlan0`/`wlan1`) | `/etc/hostapd/wlan{0,1}.conf`（预置 `.example`） | 默认射频关闭防未授权接入；使用官方 `openwrt/mt76`（+ 本地 AN7581 NPU/WED 补丁集）与 `wed_enable=Y npu_enable=1` |
| 通用 xPON 协议代理 | `pond` + `ponctl`（`pondctl` 软链） | `/etc/pon/pon.conf`（标准 INI） | 纯 ISO C11 自研（`pon-userspace`），零第三方依赖与零 Rust；`pon-core` 自动启用 `pond@line0.service`，通过 `pon_hal_ops_t` 解耦硬件 |
| 升级保留白名单 | `initramfs-overlay-ubi` | `/etc/sysupgrade.conf` | 跨版本刷机保留的额外路径列表 |
| SSH 远程管理 | `openssh-server` | `/etc/ssh/sshd_config.d/` | 完整 SFTP / 现代公钥支持 |
| VoIP（可选） | `baresip-core` | `/etc/baresip/` | 对接 `an7581-pcm` ALSA 声卡 |

### 4.2 数据转发路径与硬件卸载闭环

```text
[光纤 PON] ──> pon0 (gdm2) ──> pon0.<VLAN> ──> ppp0 (pppd)
                  │                                │
                  ▼                                ▼
         Airoha NPU (PPE Flowtable + MT7916 WED) <── nftables flowtable (flags offload)
                  ▲                                ▲
                  │                                │
         br-lan (MACAddressPolicy=none) <── lan1 (2.5G gdm4) + lan2..4 (DSA) + wlan0/wlan1
```

---

## 5. 运行时五大关键暗坑与加固措施

### 5.1 通用纯 C11 PON 服务架构（`pond` / `ponctl` / `pon_hal_ops_t`）
DROS 以纯 ISO C11（`-std=gnu11 -Wall -Wextra -Werror`、自包含 AES-128-CMAC、仅依赖 `libc` 与 `libm`）在 `packages/pon-userspace/` 实现厂商无关的通用 PON 用户态服务，并彻底拆分为 `features/pon-core`（协议与服务层）和 `features/pon-airoha-xpon`（`requires: [pon-core]`，内核模块与 `10-pon0-gdm2.link` 硬件适配层）：

1. **原生 Stage-1 初始化与 Epoch Bounce（无 shell 预启动脚本）**：`pond@line0.service` 直接执行 `/usr/sbin/pond --config /etc/pon/pon.conf --line %i`（配置 `ConditionPathExists=/etc/pon/pon.conf`、`RuntimeDirectory=pond`、`RestartPreventExitStatus=78`，**不设置 `ProtectKernelTunables=yes`** 以允许写 sysfs）。启动阶段：
   - 最多等待 `dev_wait_timeout`（默认 15s，支持环境变量 `PON_DEV_WAIT_TIMEOUT` 覆盖）；在无 PON 硬件环境（如 QEMU `virt`）中优雅返回退出码 **`78` (`EX_CONFIG`)**，避免 `systemd` 反复重启报错；
   - 若配置了线路模式则调用 `hal->set_mode`，规范化后调用 `hal->set_identity`，再回读有效模式自动选择 **OAM**（EPON）或 **OMCI**（GPON/XG-PON/XGS-PON）；
   - 当 `pon_dev` 处于 `IFF_UP` 且模式处于 `pending` 或待生效 SN 与 `active_sn` 不一致时，经 `SIOCSIFFLAGS` 执行一次 `DOWN -> UP` **epoch bounce**，随后拉起控制网口并进入单线程 `ppoll()` 事件循环（`AF_PACKET` 收发 + `/run/pond.<line>.sock` `0600` Unix IPC + `SIGINT`/`SIGTERM` 清理 + `pon_omci_agent_next_timeout_ms()` 定时器）。
2. **标准 INI 配置与三级身份默认值**：`/etc/pon/pon.conf` 采用标准 INI 格式（`[line.<name>]`、`[omci.<name>]`、`[oam.<name>]`）。协议核内零硬编码厂商名/芯片名，所有身份字段按三级解析：
   - **第一级**：`/etc/pon/pon.conf` 中的显式非空值优先；
   - **第二级**：硬件自动推导（若 `vendor_id` 留空且 `active_serial[0..3]` 为 4 位 ASCII 大写字母/数字则提取作为 `vendor_id`，`equipment_id`/`hw_version`/`model` 取自设备树 `model`，`sw_version`/`fw_version` 取自 `/etc/os-release`，`oam.chipset_id` 取自 HAL）；
   - **第三级**：通用 `"DROS"` 兜底。
3. **统一 CLI（`ponctl` 与 `pondctl` 软链）**：`/usr/sbin/ponctl` 提供 `show`（汇总光功率 DOM + 注册态 + 协议状态）、`status [--json]`、`mode [get|set]`、`identity [show|set]` 及 `protocol <status|datapath|events>`，并附 `/usr/bin/pondctl -> ../sbin/ponctl` 兼容多调用入口。
4. **HAL 硬件抽象接口**：所有底层差异收口于 `packages/pon-userspace/src/include/pon/hal.h` 的 `pon_hal_ops_t`（`open`/`close`/`read_hw_identity`/`get_mode`/`set_mode`/`set_identity`/`read_datapath`/`apply_datapath`/`clear_datapath`/`install_omci_msk`/`set_service_ready`/`format_status`），内置 `hal_linux_xpon.c`（Generic Netlink `xpon` v1 + sysfs）与 `hal_mock.c`（宿主机确定性单测后端）。

### 5.2 `br-lan` 原生 MAC 保护（防 NPU PPE 卸载失效）
`HG5382A` 的 `gdm1`、`gdm4`（`lan1`）与 `gdm2`（`pon0`）共用 `factory` NVMEM 中的基础 MAC。`systemd-networkd` 创建虚拟网桥时默认使用 `MACAddressPolicy=persistent`（基于 `machine-id` 哈希伪造随机 MAC），这会破坏 Airoha PPE 二层/三层硬件流表匹配。DROS 在 `20-br-lan.netdev` 中强制设置：

```ini
[NetDev]
Name=br-lan
Kind=bridge
MACAddressPolicy=none
```

### 5.3 `nftables` `flowtable` 按特性解耦与无线口动态入表
开机 `nftables.service` 执行时，`hostapd` 尚未拉起 `wlan0`/`wlan1`，且非 PON 机型不应硬编码 `pon0`。因此：
- `/etc/nftables.conf` 通过 `/etc/nftables.d/*.nft` 解耦板级接口：基础底座默认声明 `{ wan, lan1, lan2, lan3, lan4 }`，启用 `pon-airoha-xpon` 的光猫板由 `10-pon0.nft` 重定义为 `{ pon0, lan1, lan2, lan3, lan4 }`；
- `wifi-mt7916-wed` Feature 提供 `/usr/libexec/nft-flowtable-wlan-hook`，由 `hostapd` / `hostapd@` 的 `ExecStartPost=` drop-in 自动调用，动态发现活跃无线口并并入硬件加速流表。

### 5.4 无 RTC 电池设备与无人值守可靠性
- **时间连续性**：安装 Debian 官方 `fake-hwclock`（软重启保留时间戳，首启回退至固件构建时间）+ `systemd-timesyncd`，防止冷启动时间归零导致 HTTPS APT 源证书校验失败。
- **硬件看门狗**：在 `/etc/systemd/system.conf.d/00-watchdog.conf` 启用 `RuntimeWatchdogSec=30s`，弱电箱异常挂死时自动硬件复位。
- **53 端口职责收敛**：严格不安装 `systemd-resolved`；`systemd-networkd` 负责 `br-lan` 地址、DHCPv4 与 IPv6 RA，而 `dnsmasq.service`（`dnsmasq-base`）专注承担 `br-lan`/`lo` 53 端口 DNS 缓存转发，零额外包体积开销。

### 5.5 无串口开箱网络与 SSH 首启安全策略
- **默认 LAN**：`br-lan` 默认配置为 `192.168.1.1/24`，由 `systemd-networkd` 下发 DHCPv4 / IPv6 RA 并通告本机 `dnsmasq` 为默认 DNS 服务器（避免刷机后无控制台失联）。
- **SSH 注入策略**：
  - 构建期传入 `SSH_AUTHORIZED_KEYS` 时，自动写入 root 的 `authorized_keys` 并通过 `/etc/ssh/sshd_config.d/10-dros-auth.conf` 禁用密码登录；
  - 无公钥时仅在默认 LAN 允许 root 空密码 SSH 首登，强制立即修改密码；务必隔离直连。
