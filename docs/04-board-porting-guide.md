# 04. 板级扩展规范与烽火双机型移植指南

## 1. `board.yaml` 规范与继承机制（`bifrost.io/v1alpha1`）

新增一台设备时无需修改流水线代码，只需在 `boards/<vendor>/<model>/` 下添加 `board.yaml` 并在 `matrix.yaml` 中登记。系统支持通过 `inherits` 字段递归继承公共母板配置（例如 `hg5585f-common.yaml` -> `hg5585f-ct` / `hg5585f-cu`），合并规则如下：

- **字典（dict）**：递归深合并（子板字段覆盖母板）；
- **标量（str/int/bool）**：子板覆盖母板；
- **列表（list）**：`capabilities` 支持去重合并，并允许使用 `!<cap>` 前缀移除母板继承的能力；`lan_ports`、`dt_overlays` 等硬件拓扑列表由子板按需整体覆盖。

### 示例结构

```yaml
apiVersion: bifrost.io/v1alpha1
id: fiberhome_hg5585f-ct
vendor: FiberHome
model: HG5585F
variant: CT
inherits: boards/fiberhome/hg5585f-common.yaml

target:
  family: airoha
  subtarget: an7581
  arch: arm64

boot:
  format: fit-ubi-external-rootfs
  kernel_loadaddr: "0x8a000000"
  dtb: an7581-fiberhome-hg5585f-ct.dtb
  dt_overlays: []
  max_fit_size_mib: 58
  max_uncompressed_kernel_mib: 36
  flash:
    type: parallel-nand
    peb_size_kib: 128
    page_size_bytes: 2048
```

---

## 2. 首期三款烽火设备硬件差异对照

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

## 3. `factory` UBI 卷 NVMEM 校准与身份布局

烽火 AN7581 系列共用 1 MiB 的 `ubi:factory` 卷（原厂备份须先经 `pbs05/fiberhome-factory` 工具转换）：

| 偏移量 | 长度 | NVMEM 节点 | 用途说明 |
| :--- | :--- | :--- | :--- |
| `0x0000` | `0x0800` (2 KiB) | `pon_calibration` | 光收发器（GN/UX BOSA）出厂光功率与偏置校准二进制数据 |
| `0x1000` | `0x1000` (4 KiB) | `wifi_eeprom` | MT7916D 双频射频校准 EEPROM（仅 `HG5585F` 系列） |
| `0x2000` | `0x0006` (6 B) | `fiberhome_base_mac` | 基础 MAC 地址（`HG5382A` 由 `gdm1/2/4` 共享；`HG5585F` 使用 `mac-base` 偏移分配） |
| `0x2010` | `0x0008` (8 B) | `fiberhome_pon_serial` | 解码后的 8 字节 ONU PON 序列号（4 字节厂商 ID + 4 字节序列） |
| `0x2020` | `0x0020` (32 B) | `fiberhome_device_serial` | 定长 NUL 结尾产品序列号 |

> **FHS 说明**：Bifrost 不生成 OpenWrt 的 `/etc/board.json`。硬件 MAC、光校准和 MT7916 EEPROM 全部由内核通过设备树 `nvmem-cells` 原生读取；如需在用户态覆盖 PON 序列号/LOID，直接编辑 `/etc/pon/pon.conf`。

---

## 4. 扩展新设备标准操作步骤（SOP）

### 场景 A：新增同平台 `AN7581` 设备（如 `HG5585F-USB-SFP` 或 `ZN504XG-D`）
1. 确认 `targets/airoha/an7581/dts/` 中已从 `ponwrt` 同步对应 `.dts`；
2. 新建 `boards/<vendor>/<model>/board.yaml`（可 `inherits` 现有公共母板），准确填写 `kernel_loadaddr`、`dtb`、`flash`、`nvmem` 与 `lan_ports`；
3. 按实际硬件勾选 `capabilities`（如使用 EN7572 光前端则选用对应 frontend feature，纯有线则不要勾选 `wifi-mt7916-wed`）；
4. 在 `matrix.yaml` 中加入新设备条目并运行：
   ```bash
   PYTHONPATH=tools python3 -m bifrost_build validate
   PYTHONPATH=tools python3 -m bifrost_build board show <new_board_id>
   ```

### 场景 B：新增异构 SoC 平台（如 `AN7583`、`RTL9617C`）
1. 在 `targets/<soc>/<subtarget>/` 下创建 `target.yaml`、`kconfig/base.config`、`dts/` 和 `patches/<kver>/{00-mainline-backports,10-upstream-ponwrt,20-custom}/`；
2. 在 `upstreams.lock.yaml` 中登记该平台对应的上游源码/驱动仓库；
3. 新增平台专属 Feature（如 `pon-rtl9617c`），随后按场景 A 添加设备 `board.yaml` 即可接入统一构建矩阵。
