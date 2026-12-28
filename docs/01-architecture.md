# 01. 总体分层架构与原生 Debian 控制面

> **语言 / Language**：**简体中文** | [English](en/01-architecture.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 设计目标与核心约束

DROS（Debian-based Router Operating System，基于 Debian 的路由器操作系统）面向内置光猫（xPON）与千兆/2.5G 交换架构的 ARM64 路由器设备（首期覆盖 FiberHome `HG5382A`、`HG5585F-CT`、`HG5585F-CU`），核心目标是在**不魔改 Debian 核心体验**的前提下，达成小体积、高转发性能、掉电安全以及可追踪上游演进的工程体系。

### 1.1 五大架构不变量

1. **纯正 Debian 用户态（`arm64`）**：保留完整的 `glibc`、`systemd` (PID 1)、`apt`/`dpkg`、标准 `initramfs-tools` 与 `openssh-server`。
2. **零私有配置目录、零二次配置劫持**：严禁引入 `/etc/dros/` 或 OpenWrt 风格的 `/etc/config/`、`/etc/board.json`。所有子系统直接读取标准 Debian FHS 配置文件，不做类 Netplan 的二次覆盖层。
3. **目标机零 Python、单一职责工具**：宿主机/CI 流水线（`tools/`）使用 Python 3.12 编排构建与补丁追踪；路由器固件内不安装 Python，仅包含标准 POSIX `sh` 脚本、`systemd` 单元与 Rust 二进制（`airoha-pond`/`ponctl`），不设计大而全的私有管家 CLI。
4. **纯主线 FIT SquashFS 挂载**：借助主线内核 `CONFIG_MTD_UBI_BLOCK=y` 与 `loop` 设备偏移映射，彻底砍掉 OpenWrt 树外 `fitblk.c` 内核补丁。
5. **100% 兼容 `pbs05/uboot-an758x` 引导契约**：产出可直接通过 `uboot-an758x` Web 恢复页与 `ubiupdatevol` 互刷的单包 FIT（`.itb`）镜像，严格保护 `bl2`、`fip`、`ubootenv*`、`factory` 分区与卷。

---

## 2. 四层正交解耦模型

为支持从首期 `Airoha AN7581` 平滑扩展到 `AN7583`、`Realtek RTL9617C` 或其他 ARM64 路由平台，仓库配置严格划分为四层：

```text
+---------------------------------------------------------------------------------+
| Layer 4: Debian Suite (suites/)                                                 |
|   - common/: 全局 APT 无弱依赖、压缩索引、dpkg 文档排除、内核锁定、volatile 日志 |
|   - trixie/ (Debian 13), bookworm/ (Debian 12): 发行版源、包名映射与兼容性配置   |
+---------------------------------------------------------------------------------+
| Layer 3: Feature Capabilities (features/)                                       |
|   - router-core, pon-airoha-xpon, pon-frontend-paged-bosa, offload-airoha-ppe   |
|   - phy-maxlinear-gpy211, wifi-mt7916-wed, usb3-storage, voip-fxs-pcm           |
|   - 每个 Feature 封装: 内核 Kconfig 片段 + .deb 包单 + 互斥关系 + /etc 原生模板  |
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
- 内核与树外模块（`linux-image-*.deb`、`airoha-pon-modules-*.deb`、`airoha-mt76-modules-*.deb`）按 `Target × Kernel Stream` 编译一次，在 `bookworm` 与 `trixie` 间复用；
- 根文件系统（Rootfs）严格按 **`Board × Suite`** 独立组装：例如 `HG5382A` 不包含 `hostapd`、`mt76` 模块及 USB 栈，体积最优且零冗余；
- NPU 固件通过 `Provides/Conflicts: airoha-npu-firmware` 强制互斥，避免纯有线板误装 MT7916 WED 固件导致 NPU 启动失败。

---

## 3. 启动链路：标准 Debian `initramfs-tools` + 主线 `ubiblock`

`uboot-an758x` 的 Web 恢复实现（`net/lwip/httpd.c`）将上传的单个 `.itb` 文件先写入 UBI `fit.new` 卷，再原子重命名为 `fit` 卷，并在开机时执行 ``ubi read $loadaddr fit && bootm $loadaddr``，同时自动确保 `rootfs_data` 动态卷存在（首次创建时会占满全部剩余空间）。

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
| 网口固定命名 | `systemd-udevd` + DSA | `/etc/systemd/network/10-*.link` | `lan2..4` 由 DTS `label` 原生命名；`lan1`(`gdm4`)、`pon0`(`gdm2`) 通过 `.link` 按驱动路径绑定 |
| 桥接 / IP / VLAN / DHCPv6-PD | `systemd-networkd` | `/etc/systemd/network/*.{netdev,network}` | `br-lan` 强制 `MACAddressPolicy=none` 以对齐硬件交换机口 MAC |
| PPPoE 拨号 | `ppp` (`pppd`) | `/etc/ppp/peers/provider` | 配合标准 `pon`/`poff` 与 `systemd` 服务管理 |
| 防火墙与硬件加速 | `nftables` | `/etc/nftables.conf` | `flowtable` 开启 `flags offload`，直接驱动 Airoha NPU PPE 与 MT7916 WED |
| LAN DHCPv4 / DNS | `dnsmasq-base` | `/etc/dnsmasq.conf`、`/etc/dnsmasq.d/` | 禁用 `systemd-resolved`，避免 53 端口冲突 |
| Wi-Fi 6 AP（HG5585F） | `hostapd` | `/etc/hostapd/hostapd.conf` | 使用 `pbs05/mt76` + `wed_enable=Y npu_enable=1` |
| xPON 协议代理 | `airoha-pond` + `ponctl` | `/etc/pon/pon.conf` | 上游 `airoha-pond` 打 5 行 `--config` 补丁，不保留 `/etc/config/pon` |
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

### 5.1 PON 两阶段严格启动时序
上游 `openwrt-pon-userspace` 的 `airoha-pond` 只负责 OMCI/OAM 协议帧收发，不负责切换内核光口模式或下发 PLOAM SN。因此 `airoha-pond@.service` 必须按两阶段启动：
1. `ExecStartPre=/usr/libexec/pon-line-init %i`：读取 `/etc/pon/pon.conf` 对应线路段落，依次执行：
   - `ponctl --device <pon_dev> mode set <mode>`
   - `ponctl --device <pon_dev> identity set --serial <sn> --registration-id <regid>`
   - `ip link set <omci0|oam0> up`
2. `ExecStart=/usr/sbin/airoha-pond --config /etc/pon/pon.conf --line %i`

### 5.2 `br-lan` 原生 MAC 保护（防 NPU PPE 卸载失效）
`HG5382A` 的 `gdm1`、`gdm4`（`lan1`）与 `gdm2`（`pon0`）共用 `factory` NVMEM 中的基础 MAC。`systemd-networkd` 创建虚拟网桥时默认使用 `MACAddressPolicy=persistent`（基于 `machine-id` 哈希伪造随机 MAC），这会破坏 Airoha PPE 二层/三层硬件流表匹配。DROS 在 `20-br-lan.netdev` 中强制设置：

```ini
[NetDev]
Name=br-lan
Kind=bridge
MACAddressPolicy=none
```

### 5.3 `nftables` `flowtable` 无线口动态入表（防开机竞态断网）
Linux `nf_flow_table` 要求 `devices = { ... }` 列出存在的底层接口。开机 `nftables.service` 执行时，`hostapd` 尚未拉起 `wlan0`/`wlan1`，若静态写入会导致整份 `nftables` 规则加载失败。因此：
- `/etc/nftables.conf` 仅静态声明有线口：`devices = { pon0, lan1, lan2, lan3, lan4 };`（`HG5585F-CU` 全口同样有效）；
- `wifi-mt7916-wed` Feature 提供 `/usr/libexec/nft-flowtable-wlan-hook`，由 `hostapd` 的 `ExecStartPost=` 调用，执行 `nft add flowtable inet filter f { devices = { wlan0, wlan1 }; }` 动态并入硬件加速流表。

### 5.4 无 RTC 电池设备与无人值守可靠性
- **时间连续性**：安装 Debian 官方 `fake-hwclock`（软重启保留时间戳，首启回退至固件构建时间）+ `systemd-timesyncd`，防止冷启动时间归零导致 HTTPS APT 源证书校验失败。
- **硬件看门狗**：在 `/etc/systemd/system.conf.d/00-watchdog.conf` 启用 `RuntimeWatchdogSec=30s`，弱电箱异常挂死时自动硬件复位。
- **端口防冲突**：严格不安装 `systemd-resolved`，确保 `dnsmasq` 独占 53 端口。

### 5.5 无串口开箱网络与 SSH 首启安全策略
- **默认 LAN**：`br-lan` 默认配置为 `192.168.1.1/24`，并由 `systemd-networkd` 内置 `DHCPServer=yes` 下发地址（避免刷机后无控制台失联）。
- **SSH 注入策略**：
  - 构建期传入 `SSH_AUTHORIZED_KEYS` 时，自动写入管理账户 `authorized_keys` 并通过 `/etc/ssh/sshd_config.d/10-dros-auth.conf` 禁用密码登录；
  - 未传入公钥时，提供默认管理账户并强制执行 `chage -d 0`，保证首次 SSH 登录必须立即修改密码。
