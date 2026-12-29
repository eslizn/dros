# 05. VoIP 电话口（FXS/PCM）技术路线

> **语言 / Language**：**简体中文** | [English](en/05-voip-fxs-roadmap.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 上下游现状分析

烽火 `HG5585F`（及部分变体）带有 RJ11 语音电话口（FXS）。当前 Linux 6.18 与 DROS 内化补丁队列对 AN7581 语音子系统的支持处于**“SoC 控制器就绪、板级 SLIC 缺失”**阶段：

- **已就绪（SoC 层）**：`targets/airoha/an7581/patches/6.18/10-openwrt-bsp/`（编号 `250–252`，源自 Christian Marangi 提交，标记 `dros/airoha-pon` / `openwrt/openwrt`）已包含：
  - `sound/soc/airoha/an7581-pcm.c`（寄存器 `pcm@1fbd0000`，支持 8 kHz / 16 kHz 采样、2.048 MHz ZSI/PCM 时钟、最多 32 通道、8/16-bit 线性采样）；
  - `an7581-afe` 音频前端平台驱动。
- **待逆向补齐（板级层）**：开源设备树中尚未声明 `HG5382A` / `HG5585F` 主板上外挂的 **SLIC 语音编解码芯片**型号（常见方案为 MaxLinear/Lantiq `PEF3201`/`PEF3100x`、Microsemi `Le964x` 或 Skyworks `Si3217x`）及其 SPI/ZSI 片选、复位 GPIO、中断引脚与供电控制。

---

## 2. DROS 模块化预留设计（零基础体积膨胀）

为了让主线路由系统保持最小体积，同时便于未来实机探测后即插即用，采用**“内核预留模块 + DT Overlay + 可选用户态 Feature”**三段式架构：

### 2.1 内核层（默认编为模块 `=m`）
在 `targets/airoha/an7581/kconfig/base.config` 中默认开启：
- `CONFIG_OF_OVERLAY=y`（允许运行时或 FIT 中叠加板级 `.dtso`）
- `CONFIG_SND_SOC=m`
- `CONFIG_SND_SOC_AN7581_PCM=m`
- `CONFIG_SND_SOC_SIMPLE_CARD=m`

默认镜像在不启用 `voip-fxs-pcm` Feature 时不安装这些音频模块，零闪存与内存开销。

### 2.2 原厂固件 SLIC 硬件探测工具
仓库提供 POSIX `sh` 脚本 `tools/hw-probe/extract-voip-hw.sh`，用于离线分析用户备份的原厂固件解包目录或 `.dtb` 文件，快速提取：
- 常见 SLIC 驱动与符号线索（`pef` / `slic` / `le964` / `si3217` / `zarlink` / `proslic` / `dusun`）；
- SPI 总线、片选（CS）、`pcm@1fbd0000` / `zsi` 相关设备树节点；
- 涉及语音/FXS 的复位 GPIO 定义与原厂用户态语音进程引用。

用法示例：
```sh
./tools/hw-probe/extract-voip-hw.sh /path/to/unpacked-stock-rootfs
```

### 2.3 运行时 DT Overlay（`.dtso`）与 ALSA 声卡映射
完成实机板级逆向后，在 `targets/airoha/an7581/dts/` 中新增板级 Overlay（例如 `an7581-fiberhome-hg5585f-voip-slic.dtso`），绑定：
1. `spi` 控制接口与 `slic` reset/irq GPIO；
2. `&pcm` 控制器 `ZSI`/`PCM` 时钟与时隙配置；
3. `simple-audio-card` 将 CPU DAI (`&pcm`) 与 SLIC Codec 桥接为标准 Linux ALSA 声卡（`/dev/snd/pcmC0D0p` / `pcmC0D0c`）。

---

## 3. 轻量级用户态 SIP 栈：`baresip-core`

不采用动辄 15~25 MiB 的 Asterisk，DROS 的可选 `features/voip-fxs-pcm` Feature 选用 Debian 官方仓库原生的模块化 SIP 终端 **`baresip-core`**：

- **体积优势**：压缩体积仅约 **~1.5 MiB**，即使在 `HG5585F` 上叠加后整包 `.itb` 仍控制在 Bookworm `~52.2 MiB` / Trixie `~56.3 MiB`（均低于 `58 MiB` 红线）。
- **标准 FHS 路径**：配置位于 `/etc/baresip/`（`config`、`accounts`、`modules`）。
- **音频与信令对接**：
  - 媒体后端直接采用 `alsa` 模块（G.711 A-law/μ-law、G.722）；
  - 运营商 IMS/VoIP 专网 VLAN（如常见的 VLAN 46 / DHCP Option 120）通过 `systemd-networkd` 独立接口配置路由与策略；
  - 摘挂机、拨号 DTMF 与振铃控制由后续独立的极简 C 守护进程对接 SLIC 驱动 sysfs/input/gpioevent 事件后驱动 `baresip` `ctrl_tcp` 或本地 socket 接口。

---

## 4. 分阶段实施计划

1. **阶段 V1（硬件确认）**：在有 `HG5585F` 实机与原厂备份的环境下运行 `extract-voip-hw.sh` 并配合拆机丝印确认 SLIC 型号与引脚。
2. **阶段 V2（驱动与 `.dtso` 调通）**：移植/编写对应 SLIC 内核 Codec 驱动与 `.dtso`，加载后确认 `aplay -l` / `arecord -l` 正常枚举出 ALSA 设备并完成本地回环测试。
3. **阶段 V3（SIP 呼入呼出）**：启用 `voip-fxs-pcm` Feature，验证 `baresip-core` 经运营商 IMS 专网注册与语音双向通话。
