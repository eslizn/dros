# AN7581 Device Tree Sources (`dts/`)

本目录用于在 M1 阶段承接从 `pbs05/ponwrt`（`target/linux/airoha/dts/`）同步而来的设备树源码（`.dts` / `.dtsi`），以及 Bifrost 自维护的运行时 Overlay（`.dtso`，例如后续逆向完成的 VoIP SLIC 扩展）。

首期同步范围：
- `an7581.dtsi`、`an7581-fiberhome-ubi-parts.dtsi`、`an7581-mt7916-npu.dtsi`
- `an7581-fiberhome-hg5382a.dts`
- `an7581-fiberhome-hg5585f-common.dtsi`
- `an7581-fiberhome-hg5585f-ct-common.dtsi`、`an7581-fiberhome-hg5585f-ct.dts`
- `an7581-fiberhome-hg5585f-cu-common.dtsi`、`an7581-fiberhome-hg5585f-cu.dts`
