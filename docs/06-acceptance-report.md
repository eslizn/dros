# 06. DROS M1 端到端验收报告

> **语言 / Language**：**简体中文** | [English](en/06-acceptance-report.md) · [文档目录](README.md) · [项目主页](../README.md)

> **验收日期**：2026-12-28（含优化轮全矩阵复验）
> **验收结论**：**全部 4 道端到端验收门禁（Gate 1–4）100% 通过（6/6 生产 FIT `.itb` 镜像 + 双发行版自动化 QEMU 验收）**。
> **内核基线（M1 验收快照）**：Linux `6.18.67-dros-an7581`（`arm64`，294 枚三层零偏移补丁，单一内核 `.deb` 跨 Debian 12 `bookworm` 与 Debian 13 `trixie` 复用）。*注：本报告记录 M1 初始全量 6 镜像基线快照；当前仓库 `upstreams.lock.yaml` 已随 `latest-lts` 流水线演进至 Linux `6.18.71-dros-an7581` 并切换为直接追踪官方 `openwrt/mt76`（`467ae2e3f190`）与 `linux-firmware`（`20261224`），均通过 Gate 1–4 复验。*
> **验证记录目录**：`build/verify/`（`gate1/audit-final.txt`、`gate2/audit.txt`、`gate2/userspace-final.txt`、`gate3/audit-final.txt`、`qemu-trixie-hg5382a/qemu-console.log`、`qemu-bookworm-hg5585f-ct/qemu-console.log`）。

---

## 1. 验收总览

| 门禁 | 验收内容 | 结果 | 关键指标 |
| :--- | :--- | :---: | :--- |
| **Gate 1** | 仓库配置校验、`ruff`、`pytest`、`shellcheck -s sh`、GitHub Actions YAML | **PASS** | `validate` 0 错误；`ruff` 0 错误；`pytest` **19/19** 通过；**8/8** POSIX `sh` 脚本 0 警告；workflow 0 非法 `inputs.*` 表达式 |
| **Gate 2** | ARM64 内核 `Image` / 3×DTB / 树外驱动 `modinfo` / NPU 固件加固 / Rust 二进制 | **PASS** | 裸 `Image` **17.14 MiB**（`≤ 36 MiB`）；3 枚 `.dtb` 合法；`mt7915e.ko` 暴露 `wed_enable`/`npu_enable`；`en7581_MT7916_npu_rv32.bin` 与原厂差异确认 3 阶段 RV32 加固已执行；`airoha-pond`/`ponctl` stripped `ARM aarch64` 且 `--config` 通过 |
| **Gate 3** | **6 份**生产 FIT `.itb` 双内存红线、`hwdb.bin` 剔除、真实 `util-linux` `losetup`、`fdtget` 对齐与审计 | **PASS** | 6 份 `.itb` 均 **`≤ 58 MiB`**（`49.04–54.80 MiB`，余量 `3.20–8.96 MiB`）；`hwdb.bin=0`、`udevadm=2`、`losetup` 非 BusyBox 硬链接；`/images/rootfs` 4 KiB 对齐；按板固件与无线分流 100% 精准 |
| **Gate 4** | `dros_build verify qemu` 双发行版（`trixie` `hg5382a` + `bookworm` `hg5585f-ct`）全链路验收 | **PASS** | `PID 1 = systemd`；`uboot-an758x` 满盘 `rootfs_data` 首启自动缩容（`1480 -> 959 LEBs`，`avail_eraseblocks = 521`）；零 `-EBUSY` 竞态；活体原子 `fit-sysupgrade`、双向 `--rollback`（`v2 -> v1 -> v2`）与 `reconcile_upper_version` 均通过 |

---

## 2. 上游基线与补丁队列（Zero-Fuzz）

| 组件 | 路径 / 来源 | 版本 / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.67` | `build/sources/linux-6.18.67.tar.xz` | SHA256 `5101aecb9198c8153f6915b5f5186333b8e5f01b7f19ae465f39c14dc3a0a54c` |
| `pbs05/ponwrt` | `build/sources/ponwrt` | `c2dec6dfb81255ba739eec13f186573318316fb8` |
| `pbs05/openwrt-pon-drivers` | `build/sources/openwrt-pon-drivers` | `bea1486fc63c4ad4c381fb179848b64b1a64e04b` |
| `pbs05/openwrt-pon-userspace` | `build/sources/openwrt-pon-userspace` | `c5c145a5dd551d78ae4627b3257d3809ffdff` |
| `pbs05/mt76` | `build/sources/airoha-mt76` | `5971819bec208570ae56cb391b5a9ee3a2d89101` |
| `linux-firmware` | `build/sources/linux-firmware/` | `airoha/en7581_npu_{data,rv32}.bin`、`mediatek/mt7916_{wa,wm,rom_patch}.bin` |

三层补丁队列（`targets/airoha/an7581/patches/6.18/`）经 `verify_patch_queue_clean()` 全量校验通过（**294 枚补丁，0 fuzz，0 offset**）：
- `00-mainline-backports`：**79** 枚（全部附带 `X-Upstream-Commit`；严格排除 `fitblk` 补丁 `510`、`mtk_bmt` 及 OpenWrt 专属启动 hack）
- `10-upstream-ponwrt`：**213** 枚（全部附带 `X-Upstream-Commit`；排除无关 Realtek PHY 与 `mtk_bmt` 补丁）
- `20-custom`：**2** 枚（`001-arm64-dts-airoha-build-fiberhome-dtbs.patch`、`002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`）

同步设备树：`targets/airoha/an7581/dts/` 共 37 份 `an7581*.dts(i)` / `an758x*.dtsi` 文件。

---

## 3. Gate 1：静态检查、CLI 集成与单元测试

统一 CLI（`tools/dros_build/cli.py`）已完成全部子命令集成并与 `.github/workflows/{build-matrix,upstream-sync}.yml` 100% 对齐：
- `upstream status | fetch | sync-ponwrt | verify-patches`
- `build kernel | packages | image --board <id> --suite <suite>`
- `verify qemu --image <itb> [--kernel <Image>] [--no-upgrade-test] [--json]`

最终复测结果：

- `PYTHONPATH=tools python3 -m dros_build validate` -> `OK: validated DROS repository at /home/antigravity/eslizn/dros`
- `ruff check tools` -> `All checks passed!`
- `PYTHONPATH=tools pytest -v tools/tests` -> **`19 passed`**（`test_dros_build.py` 7 项 + `test_m1_pipeline.py` 12 项，覆盖 `verify qemu` CLI、`hwdb.bin` 剔除、`udevadm`/`losetup` 防覆盖、空卷缩容与 `--rollback`）
- `shellcheck -s sh` -> **8/8 脚本通过，0 警告 0 错误**：
  1. `features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook`
  2. `packages/airoha-pon-userspace/libexec/pon-line-init`
  3. `packages/fit-ubi-upgrade/sbin/fit-sysupgrade`
  4. `packages/initramfs-overlay-ubi/hooks/overlay-ubi`
  5. `packages/initramfs-overlay-ubi/sbin/apt-restore-packages`
  6. `packages/initramfs-overlay-ubi/scripts/dros-ubi`
  7. `packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi`
  8. `tools/hw-probe/extract-voip-hw.sh`
- Workflow YAML 与 job 级 `if:` 表达式检查（修复原 GitHub Actions run `#52241192119` 中非法 `inputs.build_images`）：
  - `build-matrix.yml:validate`: `if=''`
  - `build-matrix.yml:build-kernel`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"`
  - `build-matrix.yml:build-image`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"`（已包含 `mtd-utils cpio xz-utils` 依赖与 `verify qemu` 步骤）
  - `upstream-sync.yml:check-upstreams`: `if=''`
  - `upstream-sync.yml:verify-patches`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.verify_patches == 'true'"`

---

## 4. Gate 2：内核、DTB、树外模块、NPU 固件与 Rust 二进制审计

### 4.1 产物清单与 SHA256

#### 内核与设备树（`build/kernel/artifacts/`）

| 文件 | 大小 (Bytes) | 大小 (MiB) | SHA256 | 校验说明 |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `17,969,664` | `17.14` | `3f7fcfb349ebfa76a30961ae2c50a3768033eb1098b8c57d62d0e70e37560320` | `≤ 36 MiB`（`37,748,736` B）PASS |
| `Image.gz` | `7,213,779` | `6.88` | `f281c9177dfd0da983210030fc25cee898f0ce76b56de5d100ce89f930b23f5a` | gzip 压缩内核 |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a airoha,an7581 airoha,en7581` / `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `fiberhome,hg5585f-ct airoha,an7581 airoha,en7581` / `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `fiberhome,hg5585f-cu airoha,an7581 airoha,en7581` / `FiberHome HG5585F CU` |

#### 内核 / 驱动 / 固件 `.deb`（`build/debs/kernel/`）

| 文件 | 大小 (Bytes) | SHA256 | 关键控制字段 |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.67-dros-an7581_6.18.67-1_arm64.deb` | `8,968,248` | `dd605548ddf57ea33f0e307be6f96cc4a27d2263f92e1e621e6c8e7287d4c2d8` | `Provides: linux-image-dros-an7581`；无 `build`/`source` 符号链接 |
| `airoha-pon-modules_6.18.67-1_arm64.deb` | `48,460` | `84f3a50a77c3129e22fc701378d6c6a4bb25b2cb98c3a65859bbd65b5ca01054` | `Depends: linux-image-6.18.67-dros-an7581` |
| `airoha-mt76-modules_6.18.67-1_arm64.deb` | `123,564` | `6cf5f0b8e22b8ad83be1460dfb8b2b2c31f8ac9ad37c365d2ab00c9e7ddb6ed3` | `Depends: linux-image-6.18.67-dros-an7581`；安装至 `updates/airoha-mt76/` |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,928` | `3ca61d562f9e5a448843ea0b9ddbf91f6716263321c228716b00527116fb15fa` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,872` | `fc66e1efa3b0aa78ae47e0a96d0b23d75b360d4f0f1e965a4802d9c96489c78f` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |

#### 用户态 `.deb`（`build/debs/userspace/`，优化轮重建）

| 文件 | 大小 (Bytes) | SHA256 | 关键控制字段 |
| :--- | ---: | :--- | :--- |
| `airoha-pon-userspace_0.3.0-dros1_arm64.deb` | `297,908` | `ad33bf9a8c59c268f68edfbe471fafc144b670ac9b1ede760d8aab8f14fc5ba1` | `Depends: iproute2, airoha-pon-modules` |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `5,212` | `967f3b0ab75eb2c9d3c74e90cda038ea4f827e0a22bf8ba03bc02d9c115ff0c4` | `PREREQ="udev"`、剔除 `hwdb.bin`、`udevadm`、防 BusyBox `losetup` 覆盖、满盘 `rootfs_data` 自动缩容与 UBI 重试 |
| `fit-ubi-upgrade_0.1.0_all.deb` | `2,916` | `a419de219d56038ac1ef059199266224cfc576b404d71317b05fe5cd8fa3d0d1` | `Depends: mtd-utils, device-tree-compiler`；含 `--rollback` 原子回滚与 `retry_ubi_cmd` |

### 4.2 关键内核模块 `modinfo` 审计摘要

全部 `.ko` 均为 `ELF 64-bit LSB relocatable, ARM aarch64`，`vermagic` 均为 `6.18.67-dros-an7581 SMP preempt mod_unload aarch64`：

- `airoha-xpon.ko`（`extra/`）：`name: airoha_xpon`，`depends: airoha-pon-frontend-core`，`alias: of:N*T*Cairoha,an7581-xpon-mac`；暴露 `xgpon_stock_bwmap`、`rx_mbi_threshold`、`serial_number`、`registration_id`。
- `airoha-paged-bosa.ko`（`extra/`）：`name: airoha_paged_bosa`，`depends: airoha-pon-frontend-core`，匹配 `fiberhome,hg5x-bosa` / `uxfastic,ux3363` / `semtech,gn28l95`。
- `airoha-en7572.ko`（`extra/`）：`name: airoha_en7572`，`depends: airoha-pon-frontend-core`，匹配 `airoha,en7572`。
- `mt7915e.ko`（`updates/airoha-mt76/`）：`depends: mt76-connac-lib,mt76,mac80211,cfg80211`，PCI ID 覆盖 `14c3:7916` 等；暴露全部关键卸载参数：
  - `parm: wed_enable:Enable Wireless Ethernet Dispatch support (bool)`
  - `parm: npu_enable:Enable the Airoha NPU Wi-Fi RX offload path (default: 1) (bool)`
  - `parm: npu_fast_flag:Enable 98K NPU 5GHz dual-core fast pipeline (default: 1) (bool)`
  - `parm: npu_intra_bss_offload:Enable direct intra-BSS PPE offload`
  - `parm: npu_fin_relearn:Revalidate FIN TCP payload with a reason-aware PPE backend (bool)`
  - `parm: wed_red_enable:Enable WA RED congestion drop when WED is active (default: 1) (bool)`
- `an7581-pcm.ko`（`kernel/sound/soc/airoha/`）：`name: an7581_pcm`，`depends: snd-pcm,snd-soc-core`，匹配 `airoha,an7581-pcm`。
- `nandsim.ko`（`kernel/drivers/mtd/nand/raw/`）：`name: nandsim`（用于 Gate 4 256 MiB Parallel NAND 仿真）。

### 4.3 NPU 固件加固校验（3 阶段 RV32 TDMA Pass）

- 有线版 `en7581_npu_data.bin`：`0e742e7bef0d8f4c1537d7c17de9b601274e42b18660dfde6deba81ac395c761`
- 有线版 `en7581_npu_rv32.bin`：`6e7b9cb9769398d5c0a603d758626719ee83610e0dd2a5bc0b66258e2ad1057f`
- MT7916 版 `en7581_MT7916_npu_data.bin`：`11013d492120f406586413bad2689305f2713da2f0ebdde21feaf03fc93b0e3a`
- MT7916 版 `en7581_MT7916_npu_rv32.bin`：
  - 原厂输入：`d74aa2f81214fda24725529a6000bb05c22c2da6f40dfd63f0c20ef067db08af`
  - 经 `tdma_length_guard.py -> pipeline_order.py -> tdma_enqueue_lock.py` 加固输出：`c2ac0920cf8ba5cf9a3168335ab0557d04cf83afc5090b40afaff207c3140339`（**校验通过：与原厂二进制不同**）

### 4.4 Rust 用户态二进制 `qemu-aarch64-static` 校验

- `/usr/sbin/airoha-pond`（`594,768` B）与 `/usr/sbin/ponctl`（`398,064` B）均为 `ELF 64-bit LSB pie executable, ARM aarch64, dynamically linked, stripped`；`/usr/bin/pondctl -> ../sbin/airoha-pond`。
- `qemu-aarch64-static -L /usr/aarch64-linux-gnu` 执行结果：
  - `airoha-pond --help` -> `Usage: airoha-pond [--config PATH] --line NAME`
  - `ponctl --help` -> 完整列出 `list / status / control / identity / mode / data-path`
  - `airoha-pond --config etc/airoha-pon/pon.conf --line line0` -> `PON agent selected OMCI: line=line0 interface=omci0 mode=driver-default`

---

## 5. Gate 3：FIT `.itb` 镜像红线与 SquashFS / FHS 审计

### 5.1 全部 6 份生产镜像（`out/`，红线 `≤ 58.00 MiB` / `60,817,408` B）

| 镜像文件 | 总大小 (Bytes / MiB) | 距 58 MiB 余量 | `load` / `entry` | `kernel_gz` | `dtb` | `initramfs` | `rootfs` (`pos` + `size`) | SHA256 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| `dros-trixie-6.18-fiberhome_hg5382a.itb` | `55,611,392` (`53.04 MiB`) | `4.96 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `6,472,708` | `13721600` + `41889792` | `f6abecdc920e59b7fbf2c76544e1b13f5f024a89450e5d388779fc15f031a774` |
| `dros-trixie-6.18-fiberhome_hg5585f-ct.itb` | `57,466,880` (`54.80 MiB`) | `3.20 MiB` | `0x8a000000` | `7,213,779` | `24,248` | `6,463,884` | `13713408` + `43753472` | `c7c53973ec89127cafcea2d77cb5e391236c32ae75fd619276ad627081a460e0` |
| `dros-trixie-6.18-fiberhome_hg5585f-cu.itb` | `57,466,880` (`54.80 MiB`) | `3.20 MiB` | `0x8a000000` | `7,213,779` | `23,926` | `6,463,756` | `13713408` + `43753472` | `6cc778976b6fcd19141b34b29be011cd276dc80699095a6c03c5773ce51abcf5` |
| `dros-bookworm-6.18-fiberhome_hg5382a.itb` | `51,425,280` (`49.04 MiB`) | `8.96 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `4,350,744` | `11599872` + `39825408` | `ec6a76b6042f9ce4baf0b9f952de891b8fd847df8fec30cf939968afdfbdd39f` |
| `dros-bookworm-6.18-fiberhome_hg5585f-ct.itb` | `53,198,848` (`50.73 MiB`) | `7.27 MiB` | `0x8a000000` | `7,213,779` | `24,248` | `4,338,724` | `11587584` + `41611264` | `5a127de5f4542b977d2ebeb4ad5cb2b01de9a0f3fbc43032c42cb41c8e5f4f1c` |
| `dros-bookworm-6.18-fiberhome_hg5585f-cu.itb` | `53,198,848` (`50.73 MiB`) | `7.27 MiB` | `0x8a000000` | `7,213,779` | `23,926` | `4,337,704` | `11587584` + `41611264` | `85a0d6e295ce6136ab0a3ccac27159e1b040c53621fad6142b5f9112e71efd59` |

> **体积优化结果**：在 `packages/initramfs-overlay-ubi/hooks/overlay-ubi` 中设置 `PREREQ="udev"` 并剔除未压缩约 `13.5 MiB` 的 `hwdb.bin` 后，`trixie` 的 `initramfs.cpio.xz` 由约 `7.84 MiB` 降至 `6.16–6.17 MiB`，整包 `.itb` 缩减约 **`1.7 MiB`**（`hg5382a` `54.71 -> 53.04 MiB`，`hg5585f-ct/cu` `56.51 -> 54.80 MiB`，余量扩大至 **`3.20–4.96 MiB`**）；`bookworm` 全系位于 **`49.04–50.73 MiB`**，留有 **`7.27–8.96 MiB`** 余量。全部 6 份 `initramfs` 均已校验 `hwdb.bin=0`、`udevadm=2`、且包含真实 `util-linux` `losetup`（`trixie` `199,120 B`、`bookworm` `133,384 B`，非 BusyBox 硬链接）。

### 5.2 直接 `dd` + `unsquashfs` 解包与 FHS 审计结果（6/6 PASS）

对每份 `.itb` 按 `fdtget` 读取的 `/images/rootfs` `data-position` / `data-size`（均严格 4096 B 对齐）直接提取 SquashFS 并解包验证：

- **禁项清零**：零 `/usr/bin/python*`、零 `/etc/dros`、零 `/etc/config`、零 `/etc/board.json`、零 `/etc/pon`、`systemd-resolved` 未安装、`dpkg --audit` 为空、`/boot/{vmlinuz,initrd.img}-*` 已剔除、`/var/cache/apt/archives/*.deb` 已清空。
- **FHS 与加固项齐备**：`/etc/airoha-pon/pon.conf`、`/etc/dnsmasq.conf`、`/etc/nftables.conf`（及 `/etc/nftables.d/10-pon0.nft`）、`/etc/systemd/network/20-br-lan.netdev`（含 `MACAddressPolicy=none`）、`01nodoc`、`02compress-indexes`、`00-hold-kernel`（锁定 `linux-image-* linux-headers-* airoha-pon-modules airoha-pon-modules-* airoha-mt76-modules airoha-mt76-modules-* initramfs-overlay-ubi`）、`/etc/image-id`、`/usr/sbin/airoha-pond`、`/usr/sbin/ponctl`、`/usr/sbin/fit-sysupgrade`（含 `ubirename` 原子交换、`--rollback` 与 `retry_ubi_cmd`）、`/usr/bin/login`、`/usr/sbin/ubirename`、`overlay-ubi`（含 `ubi_has_staging_reserve` 与 `overlay_dir_is_empty` 满盘自动缩容）全部存在。
- **按板分流精确匹配**：
  - `hg5382a`（`trixie` / `bookworm`）：仅含 `en7581_npu_{data,rv32}.bin`；无 `MT7916` 固件、无 `mediatek/` 目录、无 `hostapd`、无 `mt7915e.ko`。
  - `hg5585f-ct` / `hg5585f-cu`（`trixie` / `bookworm`）：仅含 `en7581_MT7916_npu_{data,rv32}.bin` + 精确 3 个 `mediatek/mt7916_{rom_patch,wa,wm}.bin` + `hostapd` + `updates/airoha-mt76/mt7915e.ko`。

---

## 6. Gate 4：双发行版自动化 QEMU `aarch64` + `nandsim` 全链路验收

已将原手工验收沉淀为标准 CLI 子命令 `python3 -m dros_build verify qemu`（`tools/dros_build/qemu_verify.py`），默认传入 `dros.nandsim_uboot_full_data=1` 模拟实机 `uboot-an758x` 首次创建占满 100% 剩余 LEB 的空白 `rootfs_data` 动态卷，并自动验证首启缩容、服务活性、`nft -c`、`airoha-pond`/`ponctl`、`apt` `-1` 锁定、活体原子 `fit-sysupgrade`、双向 `fit-sysupgrade --rollback`（`v2 -> v1 -> v2`）与跨版本 `reconcile_upper_version`。

### 6.1 双发行版验收汇总矩阵

| 测试项 | `trixie` × `fiberhome_hg5382a` | `bookworm` × `fiberhome_hg5585f-ct` |
| :--- | :---: | :---: |
| 命令 | `verify qemu --image out/dros-trixie-6.18-fiberhome_hg5382a.itb --kernel build/kernel/artifacts/Image --work-dir build/verify/qemu-trixie-hg5382a --json` | `verify qemu --image out/dros-bookworm-6.18-fiberhome_hg5585f-ct.itb --kernel build/kernel/artifacts/Image --work-dir build/verify/qemu-bookworm-hg5585f-ct --json` |
| 控制台日志 | `build/verify/qemu-trixie-hg5382a/qemu-console.log` | `build/verify/qemu-bookworm-hg5585f-ct/qemu-console.log` |
| `pid1` | `systemd` | `systemd` |
| `overlay_mount` | `ok`（SquashFS + UBIFS `compr=zstd`） | `ok`（SquashFS + UBIFS `compr=zstd`） |
| `simulate_uboot_full_data` | `true`（`1480 -> 959 LEBs`，`182.1 -> 118.0 MiB`） | `true`（`1480 -> 959 LEBs`，`182.1 -> 118.0 MiB`） |
| `avail_eraseblocks` | **`521`**（`>= 500`） | **`521`**（`>= 500`） |
| `services` / `nft -c` | `ok`（`systemd-networkd`/`ssh`/`nftables` `active`） | `ok`（`systemd-networkd`/`ssh`/`nftables` `active`） |
| `pon_tools` | `ok`（`POND_OK` / `PONCTL_OK` / OMCI） | `ok`（`POND_OK` / `PONCTL_OK` / OMCI） |
| `apt_hold` | `ok`（`Pin-Priority: -1`） | `ok`（`Pin-Priority: -1`） |
| `fit_sysupgrade` | `ok`（`fit.new` `432 LEBs` / `53.1 MiB`，`SYSUPGRADE_RC=0`） | `ok`（`fit.new` `413 LEBs` / `50.8 MiB`，`SYSUPGRADE_RC=0`） |
| `rollback_roundtrip` | `ok`（`RB1_RC=0` -> `v1`，`RB2_RC=0` -> `v2`） | `ok`（`RB1_RC=0` -> `v1`，`RB2_RC=0` -> `v2`） |
| `reconcile_upper_version` | `ok`（保留配置 + `STALE_PURGED=yes` + `APT_PRESERVED=yes`） | `ok`（保留配置 + `STALE_PURGED=yes` + `APT_PRESERVED=yes`） |
| UBI `-EBUSY` 报错 | **0 条** | **0 条** |

### 6.2 首启满盘 `rootfs_data` 自动缩容实录（`qemu-console.log` 摘录）

```text
Volume ID 0, size 521 LEBs (67221504 bytes, 64.1 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "fit", alignment 1
Set volume size to 190955520
Volume ID 1, size 1480 LEBs (190955520 bytes, 182.1 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "rootfs_data", alignment 1
[   14.858077] UBIFS (ubi0:1): default file-system created
[   14.882455] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
overlay-ubi: resizing full-disk rootfs_data to reserve 64 MiB for atomic upgrades
[   14.963999] UBIFS (ubi0:1): un-mount UBI device 0
Volume ID 1, size 959 LEBs (123734016 bytes, 118.0 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "rootfs_data", alignment 1
[   15.536703] UBIFS (ubi0:1): default file-system created
[   15.541079] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
AVAIL_LEBS=521
```

> **说明**：`nandsim` 为内存模拟闪存，整机冷重启会清空模拟闪存内容；因此 `verify qemu` 在同一运行实例内完成满盘缩容、活体 `fit.new` -> `ubirename` 原子升级、两次 `--rollback` 往返核验（直接挂载切换后的 `fit` 卷检查 `/etc/image-id`），以及基于切换后新版 SquashFS 的 `reconcile_upper_version` 演练。

---

## 7. 验收与优化过程中发现并修复的真实缺陷（10 项）

| # | 发现阶段 | 问题根因 | 修复措施 |
| :---: | :--- | :--- | :--- |
| 1 | 预审 | `fit-sysupgrade` 检查 `/images/kernel`，而 `fit_image.py` 生成 `/images/kernel-1` | `fit-sysupgrade` 兼容 `/images/kernel-1` 与 `/images/kernel` |
| 2 | 预审 | `overlay-ubi` `preserve_sysupgrade_paths()` 仅读取 `upper/etc/sysupgrade.conf`，未修改过的默认白名单会被跳过 | 增加回退读取 `${rom}/etc/sysupgrade.conf` |
| 3 | Gate 1 | `tools/tests/test_dros_build.py:70` 的 `shutil.copytree` 未忽略 `build/`（~5 GiB），导致 `pytest` 卡死并填满 `/tmp` | 在 `ignore_patterns` 中新增 `"build", "out", ".pytest_cache", ".ruff_cache"` |
| 4 | Gate 1/4 | `suites/common/apt/preferences.d/00-hold-kernel` 仅写 `airoha-pon-modules-*` / `airoha-mt76-modules-*`，未匹配裸包名；两份 feature YAML 含旧 Kconfig 符号名 | 补齐裸包名锁定并修正 `CONFIG_PHY_AIROHA_AN7581_USB` / `CONFIG_NET_AIROHA_SOC_WED` + `CONFIG_NET_MEDIATEK_WED_COMMON` |
| 5 | Gate 4 | ① `setup_nandsim_fit()` 硬编码 `/dev/mtd1`（QEMU `-M virt` 中 `mtd0` 为 NOR flash，`nandsim` 分区 1 为 `mtd2`）；② Debian 13 `trixie` 移除了 `login` 的 `Essential: yes` 标记，导致串口无法登录 | ① 新增 `find_mtd_index()` 按分区名动态解析；② 在 `rootfs.py` 中显式安装 `login` |
| 6 | Gate 4 | ① 活体系统 `ubiblock0_0` 占用 `ubi0:0(fit)` 导致 `ubiupdatevol` 返回 `-EBUSY`；② `--variant=apt` 未含 `netbase`（`/etc/protocols`），`nftables.conf` 中 `ipv6-icmp` 解析失败 | ① `overlay-ubi` 为 `rootfs_data` 预留 `64 MiB` 未分配空间，`fit-sysupgrade` 改用 `fit.new` + `ubirename /dev/ubi0 fit fit.old fit.new fit` 原子交换；② `nftables.conf:22` 改用 `libnftables` 内置关键字 `icmpv6` |
| 7 | 优化轮 | Debian 12 `bookworm` 尚未拆分出 `firmware-mediatek` 包，构建 `hg5585f-ct/cu` 时 `apt` 报 `Unable to locate package` | 将 `firmware-mediatek` 加入 `suites/bookworm/suite.yaml` 的 `excluded_packages`（`rootfs.py` 已从 `build/sources/linux-firmware/mediatek/` 直注入 3 份 `mt7916_*.bin`） |
| 8 | 优化轮 | `initramfs` 中 `systemd-udevd` 在 `ubimkvol` 后瞬时打开 `/dev/ubi0_X`，与紧随其后的 `UBI_EXCLUSIVE` 操作（`ubiupdatevol`/`ubirmvol`/`ubirename`）竞态触发 `-EBUSY`（`error 16`） | 在 `hooks/overlay-ubi` 引入 `udevadm`，在 `overlay-ubi` 与 `fit-sysupgrade` 中增加 `settle_udev` 及 6 次重试的 `retry_ubi_cmd` / `stream_fit_to_ubi`（双发行版 QEMU 日志已清零 `-EBUSY`） |
| 9 | 优化轮 | 主线 Linux `fs/ubifs/sb.c`（`create_default_filesystem()`）在挂载空白动态 UBI 卷时会自动格式化并返回 `0`，导致仅靠 `if ! mount -t ubifs` 无法触发 `uboot-an758x` 满盘 `rootfs_data` 缩容 | 新增挂载后 `overlay_dir_is_empty()` 检测；若剩余未分配 LEB 不足 `64 MiB` 且卷为空（或含 `.factory-reset`），立即卸载、`ubirmvol`、按预留 `64 MiB` 重建并重挂 |
| 10 | 优化轮 | `hooks/overlay-ubi` 加上 `PREREQ="udev"` 后执行顺序排在 `zz-busybox` 之后，`copy_exec` 见 `${DESTDIR}/usr/sbin/losetup` 已存在便跳过覆盖，留下缺少 `--show`/`--sizelimit` 的 BusyBox 硬链接（且 Bookworm `/tmp` 位于 `overlay` 上层导致 `qemu_verify.py` 的 `cp -a /run/overlay/upper /tmp/ov-test/upper` 自递归） | `hooks/overlay-ubi` 在 `copy_exec` 前显式删除既有 `${DESTDIR}/{sbin,usr/sbin}/${tool}`；`qemu_verify.py` 升级后立即删除 `/tmp/v2.itb` 并在 `/run/ov-test`（独立 `tmpfs`）中完成对账校验 |

此外，在内核编译期将 `an7581-pcm.c` 的 `.pcm_new` -> `.pcm_construct` 适配固化为 `targets/airoha/an7581/patches/6.18/20-custom/002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`，确保从零重建可 100% 复现。

---

## 8. 后续实机验证与推进状态

1. **待实机验证**：在真实 FiberHome `HG5382A` / `HG5585F-CT` / `HG5585F-CU`（`pbs05/uboot-an758x`）上验证冷启动、TFTP/Web 恢复页互刷以及 `factory` NVMEM 光校准与 MT7916 EEPROM 读取。具体刷机、运维与回滚步骤见 [07-flashing-and-operations.md](07-flashing-and-operations.md)。
2. **已完成并验证**：`uboot-an758x` 满盘 `rootfs_data` 首启自动预留 `64 MiB` 缩容、`fit-sysupgrade --rollback` 原子回滚与 `dros_build verify qemu` 自动化验收。
3. **已完成并验证**：Debian 13 `trixie` `initramfs` 剔除 `hwdb.bin`，`hg5585f-ct/cu` 距 `58 MiB` 红线余量从 `1.49 MiB` 扩大至 **`3.20 MiB`**（`hg5382a` 扩大至 **`4.96 MiB`**）。
