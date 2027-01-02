# 04. 板级扩展规范与烽火双机型移植指南

> **语言 / Language**：**简体中文** | [English](en/04-board-porting-guide.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. `board.yaml` 规范与继承机制（`dros.io/v1alpha1`）

新增一台设备时无需修改流水线代码，只需在 `boards/<vendor>/<model>/` 下添加 `board.yaml` 并在 `matrix.yaml` 中登记。系统支持通过 `inherits` 字段递归继承公共母板配置（例如 `hg5585f-common.yaml` -> `hg5585f-ct` / `hg5585f-cu`），合并规则如下：

- **字典（dict）**：递归深合并（子板字段覆盖母板）；
- **标量（str/int/bool）**：子板覆盖母板；
- **列表（list）**：`capabilities` 支持去重合并，并允许使用 `!<cap>` 前缀移除母板继承的能力；`lan_ports`、`dt_overlays` 等硬件拓扑列表由子板按需整体覆盖。

### 示例结构（变体继承子板）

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

完整独立板卡定义（如 `boards/fiberhome/hg5382a/board.yaml`）还包含 `vendor`、`model`、`target`（`family`/`subtarget`/`arch`）、`boot.format`（`fit-ubi-external-rootfs`）、`boot.kernel_loadaddr`、`boot.max_fit_size_mib: 58`、`boot.max_uncompressed_kernel_mib: 36`、`boot.flash`（`type: parallel-nand`、`size_mib: 256`、`peb_size_kib: 128`、`page_size_bytes: 2048`）以及 `nvmem` 卷偏移声明。

---

## 2. 即插即用能力模块清单（`features/`）

新板卡在 `capabilities:` 中按硬件组合以下模块，构建系统会自动汇总 Kconfig 片段、`.deb` 包、原生 `/etc` 模板及互斥替换规则：

| Feature ID | 默认启用 | 说明 | 核心包 / 内核配置 |
| :--- | :---: | :--- | :--- |
| `router-core` | 随板声明 | 原生 Debian 路由底座（网络、防火墙、PPPoE、DHCPv4/RA、`dnsmasq-base` DNS 缓存转发、UBI Overlay 启动与升级） | `nftables`, `ppp`, `dnsmasq-base`, `initramfs-overlay-ubi`, `fit-ubi-upgrade`, `CONFIG_WIREGUARD=m` |
| `pon-core` | 依赖自动引入 | 通用纯 C11 PON 用户态栈（`/etc/pon/pon.conf`，启用 `pond@line0.service`，`20-pon0.network`，`10-pon0.nft`） | `pon-userspace`（`pond` + `ponctl`） |
| `pon-airoha-xpon` | 随板声明 | Airoha AN7581 xPON 硬件适配（`requires: [pon-core]`，内化 GPL-2.0 驱动 + `10-pon0-gdm2.link`） | `airoha-pon-modules` |
| `pon-frontend-paged-bosa` | 随板声明 | GN28L95 / UX3363 分页 BOSA 光前端支持 | 内置模块于 `airoha-pon-modules` |
| `offload-airoha-ppe` | 随板声明 | Airoha NPU PPE 有线硬件流表卸载与 `gdm1` 主口策略（与 Wi-Fi WED 固件自动互斥） | `airoha-en7581-npu-firmware` |
| `phy-maxlinear-gpy211` | 随板声明 | MaxLinear GPY211C 外置 2.5GbE PHY（`gdm4` → `lan1`） | `CONFIG_MAXLINEAR_GPHY=y` |
| `wifi-mt7916-wed` | 随板声明 | MediaTek MT7916D Wi-Fi 6 AP（含双频 `hostapd` 模板）与 AN7581 NPU WED 无线硬件卸载 | `hostapd`, `iw`, `wireless-regdb`, `airoha-mt76-modules`, `airoha-en7581-mt7916-npu-firmware` |
| `usb3-storage` | 随板声明 | USB 3.0 主机控制器、移动存储（`FAT`/`exFAT`/`NTFS3`）与 USB 网卡/4G-5G 共享备份 WAN | `CONFIG_USB_XHCI_MTK=m`, `CONFIG_USB_STORAGE=m`, `CONFIG_NTFS3_FS=m`, `CONFIG_USB_RTL8152=m`, `CONFIG_USB_NET_CDC_NCM=m`, `CONFIG_USB_NET_RNDIS_HOST=m` |
| `voip-fxs-pcm` | 否（可选） | VoIP FXS/PCM 语音预留（AN7581 ASoC PCM 模块 + `baresip-core`） | `baresip-core`, `alsa-utils`, `CONFIG_SND_SOC=m` |

> **依赖自动展开**：`dros_build.loader` 会在解析板卡 `capabilities:` 时对 `FeatureSpec.requires` 执行拓扑 DFS 展开（先置依赖项、去重；缺省引用或循环依赖均立即报 `ValueError`）。例如板卡只需声明 `pon-airoha-xpon`，即可自动按 `pon-core -> pon-airoha-xpon` 顺序合入配置与软件包。

---

## 3. 首期三款烽火设备硬件差异对照

| 属性维度 | `fiberhome_hg5382a` | `fiberhome_hg5585f-ct` | `fiberhome_hg5585f-cu` |
| :--- | :--- | :--- | :--- |
| **SoC / 内存 / 闪存** | AN7581 / 512M DDR4 / 256M PNAND | AN7581 / 512M DDR4 / 256M PNAND | AN7581 / 512M DDR4 / 256M PNAND |
| **DTB** | `an7581-fiberhome-hg5382a.dtb` | `an7581-fiberhome-hg5585f-ct.dtb` | `an7581-fiberhome-hg5585f-cu.dtb` |
| **`kernel_loadaddr`** | **`0x8c000000`** | **`0x8a000000`** | **`0x8a000000`** |
| **2.5G 口 (`lan1`)** | 外部 `gdm4` + `GPY211C` (MDIO 7, GPIO34 复位) | 外部 `gdm4` + `GPY211C` (MDIO 7, GPIO34 复位) | **无**（映射至内置千兆 `gsw_port1`） |
| **千兆交换口** | `lan2..4` -> `gsw_port2..4` | `lan2..4` -> `gsw_port2..4` | `lan1..4` -> `gsw_port1..4` |
| **无线 Wi-Fi 6** | 无 | MT7916D (PCIe0+PCIe1, WED 硬卸载) | MT7916D (PCIe0+PCIe1, WED 硬卸载) |
| **USB 接口** | 无 | USB 3.0 (`usb0`) + USB 2.0 (`usb1`) | USB 3.0 (`usb0`) + USB 2.0 (`usb1`) |
| **NPU 固件包** | `airoha-en7581-npu-firmware` | `airoha-en7581-mt7916-npu-firmware` | `airoha-en7581-mt7916-npu-firmware` |
| **树外驱动包** | `airoha-pon-modules` | `airoha-pon-modules` + `airoha-mt76-modules` | `airoha-pon-modules` + `airoha-mt76-modules` |
| **EIP-93 加密引擎** | **禁用**（防 DMA 优先级反转） | **禁用**（防 DMA 优先级反转） | **禁用**（防 DMA 优先级反转） |

### 关键硬件注意事项
1. **闪存颗粒差异警示**：部分 `HG5382A` 搭载 Winbond `W29N02KVSIAF` Parallel NAND，使用 `pbs05/uboot-an758x` 刷机前必须先通过原厂 Telnet/备份确认闪存 ID 与匹配的 BL2/U-Boot 构建版本。
2. **NPU 固件互斥规则**：`features/offload-airoha-ppe` 默认提供有线版 `airoha-en7581-npu-firmware`；当板级启用 `wifi-mt7916-wed` 时，解析器自动以 `airoha-en7581-mt7916-npu-firmware` 替代前者（打包层同时声明 `Provides/Conflicts: airoha-npu-firmware` 作为双保险）。

---

## 4. `factory` UBI 卷 NVMEM 校准与身份布局

烽火 AN7581 系列共用 1 MiB 的 `ubi:factory` 卷（原厂备份须先经 `pbs05/fiberhome-factory` 工具转换）：

| 偏移量 | 长度 | NVMEM 节点 | 用途说明 |
| :--- | :--- | :--- | :--- |
| `0x0000` | `0x0800` (2 KiB) | `pon_calibration` | 光收发器（GN/UX BOSA）出厂光功率与偏置校准二进制数据 |
| `0x1000` | `0x1000` (4 KiB) | `wifi_eeprom` | MT7916D 双频射频校准 EEPROM（仅 `HG5585F` 系列） |
| `0x2000` | `0x0006` (6 B) | `fiberhome_base_mac` | 基础 MAC 地址（`HG5382A` 由 `gdm1/2/4` 共享；`HG5585F` 使用 `mac-base` 偏移分配） |
| `0x2010` | `0x0008` (8 B) | `fiberhome_pon_serial` | 解码后的 8 字节 ONU PON 序列号（4 字节厂商 ID + 4 字节序列） |
| `0x2020` | `0x0020` (32 B) | `fiberhome_device_serial` | 定长 NUL 结尾产品序列号 |

> **FHS 说明**：DROS 不生成 OpenWrt 的 `/etc/board.json`。硬件 MAC、光校准和 MT7916 EEPROM 全部由内核通过设备树 `nvmem-cells` 原生读取；如需在用户态覆盖 PON 序列号/LOID，直接编辑标准 INI 文件 `/etc/pon/pon.conf`。

---

## 5. 扩展新设备标准操作步骤（SOP）

### 场景 A：新增同平台 `AN7581` 设备（如 `HG5585F-USB-SFP` 或 `ZN504XG-D`）
1. 确认 `targets/airoha/an7581/dts/` 中已存在对应 `.dts`（非内化共享 DTS 可经 `upstream sync-openwrt` 从 `openwrt/openwrt` 同步；内化清单见 `dts/internalized-dts.txt`）；
2. 新建 `boards/<vendor>/<model>/board.yaml`（推荐 `inherits` 现有公共母板），准确填写 `kind: Board`、`kernel_loadaddr`、`dtb`、`flash`、`nvmem` 与 `lan_ports`；
3. 按实际硬件勾选 `capabilities`（纯有线不要勾选 `wifi-mt7916-wed`；若与母板不同，支持 `!<cap>` 移除继承项）；
4. 在 `matrix.yaml` 中加入新设备条目，依次执行校验、镜像构建与 QEMU 验收：
   ```bash
   PYTHONPATH=tools python3 -m dros_build validate
   PYTHONPATH=tools python3 -m dros_build board show <new_board_id>
   PYTHONPATH=tools python3 -m dros_build build image --board <new_board_id> --suite bookworm --kernel-stream 6.18
   PYTHONPATH=tools python3 -m dros_build verify qemu --image out/dros-bookworm-6.18-<new_board_id>.itb --kernel build/kernel/artifacts/Image --json
   ```

### 场景 B：新增异构 PON SoC 平台（如 `AN7583`、`RTL9617C`）
1. 在 `targets/<soc>/<subtarget>/` 下创建 `target.yaml`、`kconfig/base.config`、`dts/` 和 `patches/<kver>/{00-mainline-backports,10-openwrt-bsp,20-custom}/`；
2. 在 `upstreams.lock.yaml` 中登记该平台对应的官方上游仓库；
3. **接入通用 PON 栈（实现 `struct pon_hal_ops` 后端）**：无需重写 OMCI/OAM 协议栈或 `pond`/`ponctl`，只需在 `packages/pon-userspace/src/hal/` 新增 `hal_<soc>.c` 并实现 `packages/pon-userspace/src/include/pon/hal.h` 中的 `pon_hal_ops_t` 接口：
   - **生命周期与身份**：`open`、`close`、`read_hw_identity`（填充 `active_serial`、`dt_model`、`chipset_id`、`os_version` 供三级默认值推导）；
   - **模式与注册参数**：`get_mode`、`set_mode`、`set_identity`、`get_identity_text`；
   - **数据通路与密钥**：`read_datapath`、`apply_datapath`（成功返回 `0`，等待 Alloc-ID 返回 `-EAGAIN`，其他失败返回负 `errno`）、`clear_datapath`、`install_omci_msk`、`set_service_ready`；
   - **可观测输出**：`format_status`（输出文本或 JSON 格式光功率 DOM 与注册状态）；
   - 在 `src/hal/hal_registry.c` 注册驱动名（对应 `/etc/pon/pon.conf` 的 `driver = <name>`），并在 `Makefile` 加入编译目标。
4. 新增平台专属 Feature（如 `features/pon-rtl9617c/feature.yaml`），声明 `requires: [pon-core]`，并携带该 SoC 专属的内核模块与 `.link` 命名规则，随后按场景 A 添加设备 `board.yaml` 即可复用完整的 `pond`、`ponctl` 与构建矩阵。
