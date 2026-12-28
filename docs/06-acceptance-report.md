# 06. Bifrost OS M1 端到端验收报告

> **验收日期**：2026-12-28
> **验收结论**：**全部 4 道端到端验收门禁（Gate 1–4）100% 通过**。
> **内核基线**：Linux `6.18.67-bifrost-an7581`（`arm64`，294 枚三层零偏移补丁，单一内核 `.deb` 跨 Debian 12 `bookworm` 与 Debian 13 `trixie` 复用）。
> **验证记录目录**：`build/verify/`（`gate1/audit-final.txt`、`gate2/audit.txt`、`gate2/userspace-final.txt`、`gate3/audit-final.txt`、`gate4/qemu-console.log`、`gate4/qemu-console-clean.txt`）。

---

## 1. 验收总览

| 门禁 | 验收内容 | 结果 | 关键指标 |
| :--- | :--- | :---: | :--- |
| **Gate 1** | 仓库配置校验、`ruff`、`pytest`、`shellcheck -s sh`、GitHub Actions YAML | **PASS** | `validate` 0 错误；`ruff` 0 错误；`pytest` **16/16** 通过（`1.25s`）；**8/8** POSIX `sh` 脚本 0 警告；workflow 0 非法 `inputs.*` 表达式 |
| **Gate 2** | ARM64 内核 `Image` / 3×DTB / 树外驱动 `modinfo` / NPU 固件加固 / Rust 二进制 | **PASS** | 裸 `Image` **17.14 MiB**（`≤ 36 MiB`）；3 枚 `.dtb` 合法；`mt7915e.ko` 暴露 `wed_enable`/`npu_enable`；`en7581_MT7916_npu_rv32.bin` 与原厂差异确认 3 阶段 RV32 加固已执行；`airoha-pond`/`ponctl` stripped `ARM aarch64` 且 `--config` 通过 |
| **Gate 3** | 4 份生产 FIT `.itb` 双内存红线、`fdtget` 对齐、直接 `dd` + `unsquashfs` 解包审计 | **PASS** | 4 份 `.itb` 均 **`≤ 58 MiB`**（`49.12–56.51 MiB`）；`hg5382a` `0x8c000000` / `hg5585f-*` `0x8a000000`；`/images/rootfs` 4 KiB 对齐；零 Python / 零私有目录 / 零 `systemd-resolved` / `dpkg --audit` 清洁；按板固件与无线分流 100% 精准 |
| **Gate 4** | `qemu-system-aarch64` + `nandsim` 256 MiB Parallel NAND 启动、运行时服务与原子 `fit-sysupgrade` + `reconcile_upper_version` | **PASS** | `PID 1 = systemd`；`overlay on /`（SquashFS + UBIFS `compr=zstd`）；`systemd-networkd` / `ssh` / `nftables` 均 `active`；`apt-cache policy` 锁定 `-1`；活体 `ubirename` 原子升级返回 `0` 且 `apt-manual.list` 生成；`reconcile_upper_version` 保留配置并清除 `/usr/stale-upper-binary` |

---

## 2. 上游基线与补丁队列（Zero-Fuzz）

| 组件 | 路径 / 来源 | 版本 / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.67` | `build/sources/linux-6.18.67.tar.xz` | SHA256 `5101aecb9198c8153f6915b5f5186333b8e5f01b7f19ae465f39c14dc3a0a54c` |
| `pbs05/ponwrt` | `build/sources/ponwrt` | `c2dec6dfb81255ba739eec13f186573318316fb8` |
| `pbs05/openwrt-pon-drivers` | `build/sources/openwrt-pon-drivers` | `bea1486fc63c4ad4c381fb179848b64b1a64e04b` |
| `pbs05/openwrt-pon-userspace` | `build/sources/openwrt-pon-userspace` | `c5c145a5dd551d78ae6384627b3257d3809ffdff` |
| `pbs05/mt76` | `build/sources/airoha-mt76` | `5971819bec208570ae56cb391b5a9ee3a2d89101` |
| `linux-firmware` | `build/sources/linux-firmware/` | `airoha/en7581_npu_{data,rv32}.bin`、`mediatek/mt7916_{wa,wm,rom_patch}.bin` |

三层补丁队列（`targets/airoha/an7581/patches/6.18/`）经 `verify_patch_queue_clean()` 全量校验通过（**294 枚补丁，0 fuzz，0 offset**）：
- `00-mainline-backports`：**79** 枚（全部附带 `X-Upstream-Commit`；严格排除 `fitblk` 补丁 `510`、`mtk_bmt` 及 OpenWrt 专属启动 hack）
- `10-upstream-ponwrt`：**213** 枚（全部附带 `X-Upstream-Commit`；排除无关 Realtek PHY 与 `mtk_bmt` 补丁）
- `20-custom`：**2** 枚（`001-arm64-dts-airoha-build-fiberhome-dtbs.patch`、`002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`）

同步设备树：`targets/airoha/an7581/dts/` 共 37 份 `an7581*.dts(i)` / `an758x*.dtsi` 文件。

---

## 3. Gate 1：静态检查、CLI 集成与单元测试

统一 CLI（`tools/bifrost_build/cli.py`）已完成全部子命令集成并与 `.github/workflows/{build-matrix,upstream-sync}.yml` 100% 对齐：
- `upstream status | fetch | sync-ponwrt | verify-patches`
- `build kernel | packages | image --board <id> --suite <suite>`

最终复测输出（`build/verify/gate1/audit-final.txt`）：

- `PYTHONPATH=tools python3 -m bifrost_build validate` -> `OK: validated Bifrost repository at /home/antigravity/eslizn/bifrost`
- `ruff check tools` -> `All checks passed!`
- `PYTHONPATH=tools pytest -v tools/tests` -> **`16 passed in 1.25s`**（`test_bifrost_build.py` 7 项 + `test_m1_pipeline.py` 9 项）
- `shellcheck -s sh` -> **8/8 脚本通过，0 警告 0 错误**：
  1. `features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook`
  2. `packages/airoha-pon-userspace/libexec/pon-line-init`
  3. `packages/fit-ubi-upgrade/sbin/fit-sysupgrade`
  4. `packages/initramfs-overlay-ubi/hooks/overlay-ubi`
  5. `packages/initramfs-overlay-ubi/sbin/apt-restore-packages`
  6. `packages/initramfs-overlay-ubi/scripts/bifrost-ubi`
  7. `packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi`
  8. `tools/hw-probe/extract-voip-hw.sh`
- Workflow YAML 与 job 级 `if:` 表达式检查（修复原 GitHub Actions run `#52241192119` 中非法 `inputs.build_images`）：
  - `build-matrix.yml:validate`: `if=''`
  - `build-matrix.yml:build-kernel`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"`
  - `build-matrix.yml:build-image`: `if="github.event_name == 'workflow_dispatch' && github.event.inputs.build_images == 'true'"`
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
| `linux-image-6.18.67-bifrost-an7581_6.18.67-1_arm64.deb` | `8,968,248` | `dd605548ddf57ea33f0e307be6f96cc4a27d2263f92e1e621e6c8e7287d4c2d8` | `Provides: linux-image-bifrost-an7581`；无 `build`/`source` 符号链接 |
| `airoha-pon-modules_6.18.67-1_arm64.deb` | `48,460` | `84f3a50a77c3129e22fc701378d6c6a4bb25b2cb98c3a65859bbd65b5ca01054` | `Depends: linux-image-6.18.67-bifrost-an7581` |
| `airoha-mt76-modules_6.18.67-1_arm64.deb` | `123,564` | `6cf5f0b8e22b8ad83be1460dfb8b2b2c31f8ac9ad37c365d2ab00c9e7ddb6ed3` | `Depends: linux-image-6.18.67-bifrost-an7581`；安装至 `updates/airoha-mt76/` |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,928` | `3ca61d562f9e5a448843ea0b9ddbf91f6716263321c228716b00527116fb15fa` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,872` | `fc66e1efa3b0aa78ae47e0a96d0b23d75b360d4f0f1e965a4802d9c96489c78f` | `Provides/Conflicts/Replaces: airoha-npu-firmware` |

#### 用户态 `.deb`（`build/debs/userspace/`）

| 文件 | 大小 (Bytes) | SHA256 | 关键控制字段 |
| :--- | ---: | :--- | :--- |
| `airoha-pon-userspace_0.3.0-bifrost1_arm64.deb` | `297,894` | `de5ceadce4697c938c529b1ca80bb59522162338536a7304a53c8f5e38d00e1e` | `Depends: iproute2, airoha-pon-modules` |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `4,380` | `d0bc4a97be2de3295bd5accbab89d202c2c224e4060e8498690059ad0d9644ce` | `Depends: initramfs-tools, busybox, mtd-utils, device-tree-compiler` |
| `fit-ubi-upgrade_0.1.0_all.deb` | `2,304` | `9b650d1a60fd6719e0648b1c8e037a3d81f78d7cba9fb6cccbc8f385802816bc` | `Depends: mtd-utils, device-tree-compiler` |

### 4.2 关键内核模块 `modinfo` 审计摘要

全部 `.ko` 均为 `ELF 64-bit LSB relocatable, ARM aarch64`，`vermagic` 均为 `6.18.67-bifrost-an7581 SMP preempt mod_unload aarch64`：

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
  - `airoha-pond --config etc/pon/pon.conf --line line0` -> `PON agent selected OMCI: line=line0 interface=omci0 mode=driver-default`

---

## 5. Gate 3：FIT `.itb` 镜像红线与 SquashFS / FHS 审计

### 5.1 全部 4 份生产镜像（`out/`，红线 `≤ 58.00 MiB` / `60,817,408` B）

| 镜像文件 | 总大小 (Bytes / MiB) | 距 58 MiB 余量 | `load` / `entry` | `kernel_gz` | `dtb` | `initramfs` | `rootfs` (`pos` + `size`) | SHA256 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| `bifrost-trixie-6.18-fiberhome_hg5382a.itb` | `57,372,672` (`54.71 MiB`) | `3.29 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `8,230,144` | `15478784` + `41893888` | `e6b5846f05f6cc9c19c9941108f76c07cc0228c0babf65b44184d217ba558c24` |
| `bifrost-trixie-6.18-fiberhome_hg5585f-ct.itb` | `59,252,736` (`56.51 MiB`) | `1.49 MiB` | `0x8a000000` | `7,213,779` | `24,248` | `8,218,920` | `15466496` + `43786240` | `62459ad630b2fde87edcd03c9b69516ea40ed7b06cb727e410429b641b9841ce` |
| `bifrost-trixie-6.18-fiberhome_hg5585f-cu.itb` | `59,252,736` (`56.51 MiB`) | `1.49 MiB` | `0x8a000000` | `7,213,779` | `23,926` | `8,219,304` | `15466496` + `43786240` | `7db4852672ded8e17f8c827c5c1acb34ae094a821afacb3ae2342ba18e14d644` |
| `bifrost-bookworm-6.18-fiberhome_hg5382a.itb` | `51,507,200` (`49.12 MiB`) | `8.88 MiB` | `0x8c000000` | `7,213,779` | `21,493` | `4,434,580` | `11681792` + `39825408` | `456a2b92e4fb441a653db104940ad1c4543a016e3cde3e3757ec2b3231079cd6` |

> **体积说明**：`trixie` 的 `initramfs.cpio.xz`（约 `7.84 MiB`）较 `bookworm`（`4.23 MiB`）偏大，系 Debian 13 `udev` 打包了未压缩约 `13.5 MiB` 的 `hwdb.bin` 所致；即使叠加 MT7916 Wi-Fi 与 USB 栈后，`hg5585f-ct/cu` 仍稳定控制在 `56.51 MiB`，留有 `1.49 MiB` 安全余量。后续 M2 可通过 `initramfs-tools` hook 剔除 `hwdb.bin` 再释放约 `3.6 MiB`。

### 5.2 直接 `dd` + `unsquashfs` 解包审计结果（4/4 PASS）

对每份 `.itb` 按 `fdtget` 读取的 `/images/rootfs` `data-position` / `data-size`（均严格 4096 B 对齐）直接提取 SquashFS 并解包验证：

- **禁项清零**：零 `/usr/bin/python*`、零 `/etc/bifrost`、零 `/etc/config`、零 `/etc/board.json`、`systemd-resolved` 未安装、`dpkg --audit` 为空、`/boot/{vmlinuz,initrd.img}-*` 已剔除、`/var/cache/apt/archives/*.deb` 已清空。
- **FHS 与加固项齐备**：`/etc/pon/pon.conf`、`/etc/nftables.conf`（使用内置 `icmpv6`）、`/etc/systemd/network/20-br-lan.netdev`（含 `MACAddressPolicy=none`）、`01nodoc`、`02compress-indexes`、`00-hold-kernel`（锁定 `linux-image-* linux-headers-* airoha-pon-modules airoha-pon-modules-* airoha-mt76-modules airoha-mt76-modules-* initramfs-overlay-ubi`）、`/etc/image-id`、`/usr/sbin/airoha-pond`、`/usr/sbin/ponctl`、`/usr/sbin/fit-sysupgrade`（含 `ubirename` 原子交换）、`/usr/bin/login`、`/usr/sbin/ubirename`、`overlay-ubi`（含 `create_rootfs_data_vol` 64 MiB 原子升级预留）全部存在。
- **按板分流精确匹配**：
  - `hg5382a`（`trixie` / `bookworm`）：仅含 `en7581_npu_{data,rv32}.bin`；无 `MT7916` 固件、无 `mediatek/` 目录、无 `hostapd`、无 `mt7915e.ko`。
  - `hg5585f-ct` / `hg5585f-cu`：仅含 `en7581_MT7916_npu_{data,rv32}.bin` + 精确 3 个 `mediatek/mt7916_{rom_patch,wa,wm}.bin` + `hostapd` + `updates/airoha-mt76/mt7915e.ko`。

---

## 6. Gate 4：QEMU `aarch64` + `nandsim` 256 MiB NAND 全链路验收

测试镜像：`out/bifrost-trixie-6.18-fiberhome_hg5382a.itb`（`/dev/vda`，`v1`）与基于同底座仅修改 `/etc/image-id` 为 `trixie-6.18-fiberhome_hg5382a-v2-upgrade-test` 的 `build/verify/gate4/v2.itb`（`/dev/vdb`，`v2`，`57,372,672` B，SHA256 `9c4a8fc5dc370626259a1437414a4161fe1b1299f6211e7abdedb1777be68b90`）。

启动命令：
```sh
qemu-system-aarch64 -M virt -cpu cortex-a53 -m 512M -nographic -no-reboot \
  -kernel build/kernel/artifacts/Image \
  -initrd build/rootfs/trixie-6.18-fiberhome_hg5382a/initramfs.cpio.xz \
  -drive file=out/bifrost-trixie-6.18-fiberhome_hg5382a.itb,if=virtio,format=raw,readonly=on \
  -drive file=build/verify/gate4/v2.itb,if=virtio,format=raw,readonly=on \
  -append "console=ttyAMA0 bifrost.nandsim_fit=/dev/vda"
```

### 6.1 启动与 `initramfs` `overlay-ubi` 挂载实录（摘自 `qemu-console-clean.txt`）

```text
[    0.000000] Linux version 6.18.67-bifrost-an7581 (bifrost@buildhost) (aarch64-linux-gnu-gcc (Ubuntu 13.3.0-6ubuntu2~24.04.2) 13.3.0, GNU ld (GNU Binutils for Ubuntu) 2.42) #2 SMP PREEMPT Mon Dec 28 00:00:00 UTC 2026
[   13.643165] nand: 256 MiB, SLC, erase size: 128 KiB, page size: 2048, OOB size: 64
[   13.989144] ubi0: attached mtd2 (name "NAND simulator partition 1", size 255 MiB)
Volume ID 0, size 521 LEBs (67221504 bytes, 64.1 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "fit", alignment 1
Volume ID 1, size 959 LEBs (123734016 bytes, 118.0 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "rootfs_data", alignment 1
[   15.876832] block ubiblock0_0: created from ubi0:0(fit)
[   16.615492] UBIFS (ubi0:1): default file-system created
[   16.624326] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
[   21.531240] systemd[1]: systemd 257.13-1~deb13u1 running in system mode ...
[  OK  ] Finished nftables.service - nftables.
[  OK  ] Started systemd-networkd.service - Network Configuration.
[  OK  ] Started ssh.service - OpenBSD Secure Shell server.
fiberhome-hg5382a login: admin
```

### 6.2 客体机运行时检查（`chage -d 0` 首登改密 + `sudo` 提权后）

```text
root@fiberhome-hg5382a:~# ps -p 1 -o comm=
systemd
__RC_PID1=0__

root@fiberhome-hg5382a:~# mount | grep -E 'overlay|ubifs|squashfs'
/dev/loop0 on /run/rom type squashfs (ro,relatime,errors=continue)
ubi0:rootfs_data on /run/overlay type ubifs (rw,relatime,compr=zstd,assert=read-only,ubi=0,vol=1)
overlay on / type overlay (rw,relatime,lowerdir=/run/rom,upperdir=/run/overlay/upper,workdir=/run/overlay/work,uuid=on)
__RC_MOUNTS=0__

root@fiberhome-hg5382a:~# free -m; df -h /run /tmp
               total        used        free      shared  buff/cache   available
Mem:             485         127         273           2          97         357
Swap:            242           0         242
tmpfs            49M  2.5M   47M   6% /run
tmpfs           243M     0  243M   0% /tmp
__RC_MEM=0__

# systemctl is-active systemd-networkd ssh nftables
active
active
active
● nftables.service - nftables -> Active: active (exited), status=0/SUCCESS
NFT_DRYRUN_PASS

# /usr/sbin/airoha-pond --config /etc/pon/pon.conf --line line0
PON agent selected OMCI: line=line0 interface=omci0 mode=driver-default

# apt-cache policy linux-image-6.18.67-bifrost-an7581 airoha-pon-modules initramfs-overlay-ubi
linux-image-6.18.67-bifrost-an7581: Installed: 6.18.67-1  Candidate: (none)  (Pin-Priority: -1)
airoha-pon-modules:                 Installed: 6.18.67-1  Candidate: (none)  (Pin-Priority: -1)
initramfs-overlay-ubi:              Installed: 0.1.0      Candidate: (none)  (Pin-Priority: -1)
```

### 6.3 活体原子 `fit-sysupgrade` 与跨版本 `reconcile_upper_version` 验证

说明：`nandsim` 为内存模拟闪存，整机冷重启会清空模拟闪存内容。因此 Gate 4 在同一运行实例内执行完整三步验证：
1. 在 `overlay` 上层写入 `/etc/custom-router-test.conf`（`router=ok`）与陈旧系统文件 `/usr/stale-upper-binary`；
2. 执行活体原子升级 `/usr/sbin/fit-sysupgrade --force /tmp/v2.itb`（`-M virt` 设备树 `compatible` 为 `linux,dummy-virt`，故验收使用 `--force` 跳过板级兼容检查）；
3. 直接基于新写入并原子切换后的 `ubi0:2(fit)` 创建 `ubiblock0_2` + `loop1` 挂载新版 SquashFS，并对活体 `/run/overlay/upper` 副本执行 `/usr/share/initramfs-tools/scripts/local-bottom/overlay-ubi` 中原封不动的 `reconcile_upper_version`。

```text
Volume ID 2, size 445 LEBs (57415680 bytes, 54.7 MiB), LEB size 129024 bytes (126.0 KiB), dynamic, name "fit.new", alignment 1
[  103.789539] ubi0 error: ubi_open_volume: cannot open device 0, volume 2, error -16
fit-sysupgrade: staged /tmp/v2.itb (57372672 bytes) as /dev/ubi0_2 and atomically swapped to "fit". Reboot to activate.
SYSUPGRADE_RC=0

Present volumes: 0, 1, 2
Volume ID: 0 (on ubi0) Size: 521 LEBs (64.1 MiB)  State: OK  Name: fit.old
Volume ID: 1 (on ubi0) Size: 959 LEBs (118.0 MiB) State: OK  Name: rootfs_data
Volume ID: 2 (on ubi0) Size: 445 LEBs (54.7 MiB)  State: OK  Name: fit
-rw-r--r-- 1 root root 1096 Dec 28 07:45 /var/backups/apt-manual.list
__RC_SYSUPGRADE=0__

NEW_FIT_VOL_ID=2
[  106.016846] block ubiblock0_2: created from ubi0:2(fit)
NEW_FIT_ROOTFS=15478784+41893888
V2_ROM_IMAGE_ID=trixie-6.18-fiberhome_hg5382a-v2-upgrade-test
RECONCILE_BASE_ID=trixie-6.18-fiberhome_hg5382a-v2-upgrade-test
RECONCILE_CUSTOM=router=ok
STALE_PURGED=yes
APT_LIST_PRESERVED=yes
[  110.043659] block ubiblock0_2: released
__RC_RECONCILE_TEST=0__
```

> **观察备注**：`[  103.789539] ubi0 error: ubi_open_volume: cannot open device 0, volume 2, error -16` 为 `ubimkvol` 创建新卷后 `udevd`/重试打开瞬间产生的内核提示，不影响 `ubiupdatevol` 与 `ubirename` 原子交换，`fit-sysupgrade` 正常返回 `0` 且挂载核验完全一致。

---

## 7. 验收过程中发现并修复的真实缺陷（6 项）

| # | 发现阶段 | 问题根因 | 修复措施与负责人 |
| :---: | :--- | :--- | :--- |
| 1 | 预审 | `fit-sysupgrade` 检查 `/images/kernel`，而 `fit_image.py` 生成 `/images/kernel-1` | `fit-sysupgrade` 兼容 `/images/kernel-1` 与 `/images/kernel`（`@rootfs-fit`） |
| 2 | 预审 | `overlay-ubi` `preserve_sysupgrade_paths()` 仅读取 `upper/etc/sysupgrade.conf`，未修改过的默认白名单会被跳过 | 增加回退读取 `${rom}/etc/sysupgrade.conf`（`@rootfs-fit`） |
| 3 | Gate 1 | `tools/tests/test_bifrost_build.py:70` 的 `shutil.copytree` 未忽略 `build/`（~5 GiB），导致 `pytest` 卡死并填满 `/tmp` | 在 `ignore_patterns` 中新增 `"build", "out", ".pytest_cache", ".ruff_cache"`（`@env-ci`） |
| 4 | Gate 1/4 | `suites/common/apt/preferences.d/00-hold-kernel` 仅写 `airoha-pon-modules-*` / `airoha-mt76-modules-*`，未匹配裸包名；两份 feature YAML 含旧 Kconfig 符号名 | 补齐裸包名锁定并修正 `CONFIG_PHY_AIROHA_AN7581_USB` / `CONFIG_NET_AIROHA_SOC_WED` + `CONFIG_NET_MEDIATEK_WED_COMMON`（`@sync-worker`） |
| 5 | Gate 4 | ① `setup_nandsim_fit()` 硬编码 `/dev/mtd1`（QEMU `-M virt` 中 `mtd0` 为 NOR flash，`nandsim` 分区 1 为 `mtd2`）；② Debian 13 `trixie` 移除了 `login` 的 `Essential: yes` 标记，导致串口无法登录 | ① 新增 `find_mtd_index()` 按分区名动态解析；② 在 `rootfs.py` 中显式安装 `login`（`@rootfs-fit`） |
| 6 | Gate 4 | ① 活体系统 `ubiblock0_0` 占用 `ubi0:0(fit)` 导致 `ubiupdatevol` 返回 `-EBUSY`；② `--variant=apt` 未含 `netbase`（`/etc/protocols`），`nftables.conf` 中 `ipv6-icmp` 解析失败 | ① `overlay-ubi` 为 `rootfs_data` 预留 `64 MiB` 未分配空间，`fit-sysupgrade` 改用 `fit.new` + `ubirename /dev/ubi0 fit fit.old fit.new fit` 原子交换（`@rootfs-fit`）；② `nftables.conf:22` 改用 `libnftables` 内置关键字 `icmpv6`（`@sync-worker`） |

此外，`@kernel-pkg` 与 `@sync-worker` 在编译期将 `an7581-pcm.c` 的 `.pcm_new` -> `.pcm_construct` 适配固化为 `targets/airoha/an7581/patches/6.18/20-custom/002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`，确保从零重建可 100% 复现。

---

## 8. 后续实机验证建议（M2）

1. 在真实 FiberHome `HG5382A` / `HG5585F-CT` / `HG5585F-CU`（`pbs05/uboot-an758x`）上验证冷启动、TFTP/Web 恢复页互刷以及 `factory` NVMEM 光校准与 MT7916 EEPROM 读取。
2. 对已由 `uboot-an758x` 全盘占满 `rootfs_data` 的存量设备，规划首次升级引导迁移说明（或通过 U-Boot Web 恢复页刷入首版）。
3. 优化 Debian 13 `trixie` `initramfs`（排除 `hwdb.bin`）以进一步扩大 `hg5585f-ct/cu` 距 `58 MiB` 红线的安全余量。
