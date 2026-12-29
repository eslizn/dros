# AN7581 Device Tree Sources (`dts/`)

本目录存放 Airoha AN7581 的设备树源码（`.dts` / `.dtsi`），来源按单目录溯源原则分为两类：

- **直接来自 `openwrt/openwrt`**（`target/linux/airoha/dts/`，当前基准提交 `40216cca3332c8b60d73af2645280007caf796a6`）：与上游字节一致的共享 SoC / 参考板 DTS 文件。
- **DROS 内化维护**（`dros/airoha-pon`）：在 `openwrt/openwrt` 中不存在或已针对 PON / FiberHome / NPU / PCIe Gen2 / UBI Fastmap 修改的 `.dts` / `.dtsi` 文件，完整清单见同目录 [`internalized-dts.txt`](internalized-dts.txt)。

首期板级范围：
- `an7581.dtsi`、`an7581-fiberhome-ubi-parts.dtsi`、`an7581-mt7916-npu.dtsi`
- `an7581-fiberhome-hg5382a.dts`
- `an7581-fiberhome-hg5585f-common.dtsi`
- `an7581-fiberhome-hg5585f-ct-common.dtsi`、`an7581-fiberhome-hg5585f-ct.dts`
- `an7581-fiberhome-hg5585f-cu-common.dtsi`、`an7581-fiberhome-hg5585f-cu.dts`
