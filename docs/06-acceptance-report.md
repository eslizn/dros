# 06. DROS 端到端验收报告（纯 C11 零 Rust 与依赖内化版）

> **语言 / Language**：**简体中文** | [English](en/06-acceptance-report.md) · [文档目录](README.md) · [项目主页](../README.md)

> **验收日期**：2026-12-29
> **验收结论**：**全部 4 道端到端验收门禁（Gate 1–4）100% 通过**（依赖内化、Rust/Cargo 彻底移除、纯 ISO C11 通用 PON 服务 `pon-userspace 0.4.0-1`、`fiberhome_hg5382a` Debian 13 `trixie` 生产 FIT `.itb` 重建与实时 QEMU `aarch64` `nandsim` 全链路验收）。
> **内核基线**：Linux `6.18.71-dros-an7581`（`arm64`，294 枚三层零偏移补丁，单内核 `.deb` 跨 `bookworm` 与 `trixie` 复用）。
> **验证记录路径**：`build/verify/qemu-trixie-hg5382a-c11/qemu-console.log`（另见早先已由本轮取代的 M1 `6.18.67` 六镜像快照：`build/verify/qemu-trixie-hg5382a/`、`build/verify/qemu-bookworm-hg5585f-ct/`）。

---

## 1. 验收总览

| 门禁 | 验收内容 | 结果 | 关键指标 |
| :--- | :--- | :---: | :--- |
| **Gate 1** | 主机 C11 ASan/UBSan、`validate`、`ruff`、`pytest`、`shellcheck -s sh`、三层补丁 Zero-Fuzz 与文档/残留审计 | **PASS** | `test_core_hal` + `test_proto` 0 警告 0 报错；`validate` OK；`ruff` 0 错误；`pytest` **48/48** 通过；**9/9** `sh` 脚本 0 警告；**294/294** 补丁 0 fuzz 0 offset；16 份 Markdown 文档 0 链接/锚点/`$` 问题 |
| **Gate 2** | 物理清零 `pbs05` 缓存与 `.cargo-*`，无 `/opt/cargo/bin` 下交叉重建内化驱动、加固固件与纯 C11 用户态 | **PASS** | `cargo`/`rustc` 不在 `PATH`；`airoha-pon-modules` 4 枚 `.ko` 重建成功；MT7916 RV32 三阶段加固输出与原厂不同；`pon-userspace` `.deb` **67,246 B**（较旧版缩小约 **77%**），`pond` **198,648 B**、`ponctl` **67,576 B**，仅依赖 `libm.so.6`/`libc.so.6` |
| **Gate 3** | `fiberhome_hg5382a`（`trixie`、`6.18`）FIT `.itb` 重建、双内存红线、`4096 B` 对齐与 SquashFS 审计 | **PASS** | `.itb` **54,599,680 B（52.07 MiB）**，`≤ 58 MiB`（余量 **5.93 MiB**）；解压 `Image` **18,035,200 B（17.20 MiB）**，`≤ 36 MiB`；`/images/rootfs` 4 KiB 对齐；含 `pond`/`ponctl`/`pondctl`/`pon.conf`/`pond@.service` 及 4 枚 PON 模块，零 Python 与禁用路径 |
| **Gate 4** | `dros_build verify qemu` 实时 `aarch64` `nandsim` 启动、退出码 `78` 验证、原子升级与双向回滚 | **PASS** | `PID 1 = systemd`；满盘 `rootfs_data` 自动缩容（`1480 -> 959 LEBs`，`avail_eraseblocks = 521`）；`pond@line0.service` 唯一失败且 `ExecMainStatus=78` / `Result=exit-code` / `NRestarts=0`；`ponctl`/`pondctl` 与 `POND_EXIT=78` 通过；`fit-sysupgrade`（`424 LEBs`）、双向 `--rollback`、`reconcile_upper_version` 全通过；`-EBUSY = 0`；残留挂载 = 0 |

---

## 2. 上游基线与三层补丁队列（Zero-Fuzz）

| 组件 | 路径 / 来源 | 版本 / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.71` | `build/sources/linux-6.18.71.tar.xz` | 上游 `kernel.org` LTS 基线（`6.18` 流） |
| `openwrt/openwrt` | `upstreams.lock.yaml`（直接追踪） | `40216cca3332c8b60d73af2645280007caf796a6` |
| `openwrt/mt76` | `build/sources/airoha-mt76` | `467ae2e3f190`（`upstreams.lock.yaml` 锁定） |
| `linux-firmware` | `build/sources/linux-firmware/` | `20261224`（`airoha/en7581_npu_{data,rv32}.bin` 等） |
| `airoha-pon-modules` | 内化 `packages/airoha-pon-modules/` | `GPL-2.0-only`（见 `packages/airoha-pon-modules/ORIGIN.md`） |
| `airoha-npu-firmware` blobs | 内化 `packages/airoha-npu-firmware/blobs/` | `data`: `11013d49...b0e3a`；`rv32` 原厂: `d74aa2f8...08af` |
| `pon-userspace` | 内化纯 ISO C11 `packages/pon-userspace/` | `0.4.0-1`（无 Rust/Cargo，无外部加密库依赖） |

三层补丁队列（`targets/airoha/an7581/patches/6.18/`）在干净解压的 `build/sources/linux-6.18.71.tar.xz` 基线上执行 `dros_build upstream verify-patches --target airoha/an7581 --kernel-stream 6.18 --kernel-tree "$KDIR"`：

- 校验结果：**`OK: verified 294 patches cleanly (zero fuzz, zero offset)`**
- `00-mainline-backports`：**79** 枚（**44** 枚 `openwrt/openwrt` + **35** 枚 `dros/airoha-pon`）
- `10-openwrt-bsp`：**213** 枚（**153** 枚 `openwrt/openwrt` + **60** 枚 `dros/airoha-pon`）
- `20-custom`：**2** 枚（`001-arm64-dts-airoha-build-fiberhome-dtbs.patch`、`002-asoc-an7581-pcm-use-pcm-construct-for-6.18.patch`）

设备树（`targets/airoha/an7581/dts/`）：共 37 份 `.dts`/`.dtsi`，其中 `internalized-dts.txt` 列出 **31** 份内化文件，其余 **6** 份与 `openwrt/openwrt` 逐字节一致。

---

## 3. Gate 1：主机 C11 ASan/UBSan、静态检查、补丁与文档审计

- `make -C packages/pon-userspace clean test-asan`（`-std=gnu11 -Wall -Wextra -Werror -Wformat-security -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g`）：**0 警告、0 ASan/UBSan 错误**，`test_core_hal: all tests passed`、`test_proto: all tests passed`。
- `PYTHONPATH=tools python3 -m dros_build validate` -> `OK: validated DROS repository at /home/antigravity/eslizn/dros`。
- `ruff check tools` -> `All checks passed!`（Gate 4 修复 `qemu_verify.py` 后复验仍通过）。
- `PYTHONPATH=tools pytest -v tools/tests` -> 初始 **47/47** 通过；Gate 4 补充 `test_qemu_failed_units_policy` 后全量复跑 **`48 passed in 7.64s`**。
- `shellcheck -s sh` -> **9/9 脚本 0 警告 0 错误**：
  1. `packages/initramfs-overlay-ubi/hooks/overlay-ubi`
  2. `packages/initramfs-overlay-ubi/scripts/dros-ubi`
  3. `packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi`
  4. `packages/initramfs-overlay-ubi/sbin/apt-restore-packages`
  5. `packages/fit-ubi-upgrade/sbin/fit-sysupgrade`
  6. `features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook`
  7. `tools/hw-probe/extract-voip-hw.sh`
  8. `docker/entrypoint.sh`
  9. `tools/docker-build.sh`
- `rg` 残留审计：排除 `ORIGIN.md`、`build/`、`out/`、本报告及负向校验断言后，`packages/pon-userspace/src/{core,proto,cmd}`、`etc/`、`systemd/` 中零 `OWRT`/`OpenWrt`/`AN7581`/`ProtectKernelTunables`/旧服务名；仅保留 `packages/airoha-mt76-modules/patches/0104..0116` 与 `targets/airoha/an7581/kconfig/base.config:3` 中的历史溯源注释（非本轮阻塞项）。
- Markdown 审计（`README*.md` 与其余 `docs/**/*.md` 共 16 份文件，支持 GFM 锚点与引用块代码围栏）：**0 断链、0 失效锚点、0 误触发 `$` 公式配对**。

---

## 4. Gate 2：物理零 `pbs05` 与零 Rust 交叉构建审计

执行前物理删除 `build/sources/{openwrt-pon-drivers,openwrt-pon-userspace,ponwrt-firmware}`、`build/.cargo-git`、`build/.cargo-registry`、`build/kernel/oot/airoha-pon-modules` 及旧用户态/驱动/MT7916 固件 `.deb`；设置 `PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin`（确认 `cargo` 与 `rustc` 均不存在）。

### 4.1 内核与设备树产物（`build/kernel/artifacts/`）

| 文件 | 大小 (Bytes) | 大小 (MiB) | SHA256 | 校验说明 |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `18,035,200` | `17.20` | `51be616c544e948ba5b306f36980ca3f1afba21065f62b57b3579540762045f2` | `≤ 36 MiB`（`37,748,736` B）PASS |
| `Image.gz` | `7,231,315` | `6.90` | `b15878c7144e9817318e8d668707384f2eb39cf565d17cdf60fd9a4e78daf408` | gzip 压缩内核 |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `FiberHome HG5585F CU` |

### 4.2 `.deb` 产物清单（`build/debs/`）

| 文件 | 大小 (Bytes) | SHA256 | 说明 |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb` | `9,232,088` | `505622b38086ffb1f2ac5cd7658a5d4a9e59eabdb8acf7b9389bfd0074d31aca` | 单内核包，跨 `bookworm`/`trixie` 复用 |
| `airoha-pon-modules_6.18.71-1_arm64.deb` | `48,424` | `ba6f67aa9a83f7f84f4228dc39b774e11a362d9ef2235891eea16ffbeca8fdcc` | 本轮零 `pbs05` 自 `packages/airoha-pon-modules/` 重建（4 枚 `.ko` + `A60993.elf.{pm,dm}`） |
| `airoha-mt76-modules_6.18.71-1_arm64.deb` | `123,300` | `d85b1e42c05e1ad87a21330a1f9c3717285325b7ff27b8f37059aa6137e9f02c` | 直接追踪官方 `openwrt/mt76` |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,924` | `6fab082424136d7e61b84b3dbd2987284f2c9e79a39419173018dd5941383fcb` | 本轮重建（`rv32`: `6e7b9cb9...`，`data`: `0e742e7b...`） |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,864` | `ce474f18d9a9f2bbb6cb010b5ad3c583b92ae96efec8b33eef6be59177634d70` | 本轮零 `pbs05` 自 `blobs/` 重建并执行 3 阶段 RV32 加固 |
| `pon-userspace_0.4.0-1_arm64.deb` | `67,246` | `3ebe70f3c3295ff2d16ef5ad413123a795e70c2cf02e6693de660a6230fb4b65` | 本轮纯 C11 零 Rust 构建；`depends: []` |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `6,336` | `2dbd8f9c2e355b0fc9c4dab2780d705822c823907542295c74429f4c7bc67a27` | `PREREQ="udev"`、剔除 `hwdb.bin`、满盘 `rootfs_data` 自动缩容 |
| `fit-ubi-upgrade_0.1.0_all.deb` | `3,486` | `97f2a7c44c0711fb0292c3c322455ba7f4b9c6f89efa550077a84c5ab635ab28` | `ubirename` 原子交换与 `--rollback` |

### 4.3 内化 MT7916 NPU RV32 三阶段加固核验

- `en7581_MT7916_npu_data.bin`（`2,940` B）：`11013d492120f406586413bad2689305f2713da2f0ebdde21feaf03fc93b0e3a`
- `en7581_MT7916_npu_rv32.bin` 原厂（`98,260` B）：`d74aa2f81214fda24725529a6000bb05c22c2da6f40dfd63f0c20ef067db08af`
  - Pass 1：`ca43154ae531139f20dd320757b6e757eb7e4df312531d345721d84a4b817b34`
  - Pass 2：`1647724e5886faec6aae0dd721fc537043900e8cd54a0edab032cd91abc52426`
  - Pass 3 加固输出（`258,208` B）：`c2ac0920cf8ba5cf9a3168335ab0557d04cf83afc5090b40afaff207c3140339`（**已确认与原厂不同**）

### 4.4 纯 C11 `pon-userspace` ELF 与 `qemu-aarch64-static` 校验

解包 `pon-userspace_0.4.0-1_arm64.deb` 并执行 `aarch64-linux-gnu-readelf -h -d`：

| 二进制 | 大小 (Bytes) | 类型 | `NEEDED` 动态库 |
| :--- | ---: | :--- | :--- |
| `/usr/sbin/pond` | `198,648` | `ELF64`, `DYN (PIE)`, `AArch64`（stripped） | `libm.so.6`, `libc.so.6`, `ld-linux-aarch64.so.1` |
| `/usr/sbin/ponctl` | `67,576` | `ELF64`, `DYN (PIE)`, `AArch64`（stripped） | `libm.so.6`, `libc.so.6`, `ld-linux-aarch64.so.1` |
| `/usr/bin/pondctl` | symlink | `-> ../sbin/ponctl` | 多调用入口（`pondctl` 模式） |

`qemu-aarch64-static -L /usr/aarch64-linux-gnu` 全部通过：`pond --version`（`pond 0.4.0`）、`pond --help`、`ponctl --version`（`ponctl 0.4.0`）、`ponctl --help`、以及 `pondctl` 符号链接 `--help` 均正常输出。

---

## 5. Gate 3：FIT `.itb` 重建与双红线 / SquashFS 审计

### 5.1 镜像组成与 SHA256（`out/dros-trixie-6.18-fiberhome_hg5382a.itb`）

| 项目 | 偏移 / 参数 | 大小 (Bytes / MiB) | SHA256 | 门禁结果 |
| :--- | :--- | ---: | :--- | :--- |
| 整包 `.itb` | `load/entry = 0x8c000000` | `54,599,680`（`52.07 MiB`） | `cb8c38064e6ce68c81cd6fe0eec4f774b93135f63ae491774f4eb4773ca5b8e4` | `≤ 58.00 MiB`（余量 **`5.93 MiB`**）PASS |
| `/images/kernel-1`（`gzip`） | 压缩后 | `7,231,315`（`6.90 MiB`） | `b15878c7144e9817318e8d668707384f2eb39cf565d17cdf60fd9a4e78daf408` | 解压 `Image` `18,035,200` B（`17.20 MiB ≤ 36 MiB`）PASS |
| `/images/fdt-1` | `pos = 7,237,632` | `21,493`（`0.02 MiB`） | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a` PASS |
| `/images/ramdisk-1` | `pos = 7,262,208` | `6,312,996`（`6.02 MiB`） | `2aaa022d42e903890636d48de5d1fa51ff45db333a35acf032c9fed540f20d71` | `hwdb.bin=0`、`udevadm=2`、真实 `losetup`（`199,120 B`）PASS |
| `/images/rootfs` | `pos = 13,578,240`（`mod 4096 = 0`） | `41,021,440`（`39.12 MiB`） | `cdc2fc7b3d115566223e9ef13eb31e3adfd53abca2a387d3936c8147aee58479` | 4096 B 对齐 PASS |

> *体积对比*：相对早先 `6.18.67` Rust 版 `hg5382a`（`55,611,392 B` / `53.04 MiB`，余量 `4.96 MiB`），在内核略增（`6.18.67 -> 6.18.71`）的同时，纯 C11 切换仍使整包 `.itb` 再缩小约 **0.97 MiB**，余量扩大至 **`5.93 MiB`**。

### 5.2 SquashFS `unsquashfs -ll` 审计（5,613 行）

- **必备文件齐备**：`/usr/sbin/pond`（`198,648 B`）、`/usr/sbin/ponctl`（`67,576 B`）、`/usr/bin/pondctl -> ../sbin/ponctl`、`/etc/pon/pon.conf`（`0640`）、`/usr/lib/systemd/system/pond@.service`（Debian `trixie` usr-merge，`/lib -> usr/lib`）、`/etc/systemd/system/multi-user.target.wants/pond@line0.service -> /usr/lib/systemd/system/pond@.service`、`/etc/systemd/network/10-pon0-gdm2.link`、`/etc/systemd/network/20-pon0.network`、`/etc/nftables.d/10-pon0.nft`、4 枚 `airoha-pon-modules` `.ko`、`A60993.elf.{pm,dm}`、`en7581_npu_*`、`/etc/image-id`、`/usr/sbin/fit-sysupgrade`。
- **按板分流精确**：有线 `hg5382a` 中零 `MT7916` 固件、零 `mt7915e.ko`、零 `hostapd`。
- **禁项清零**：零 `/usr/bin/python3`、零 `/usr/lib/python3`、零 `/etc/dros/`、零 `/etc/config/`、零 `/etc/board.json`、零 `/etc/airoha-pon/`、零旧 `airoha-pond`/`airoha-ponctl`/`pon-line-init`；`/boot/{vmlinuz,initrd.img}-*` 与 APT `.deb` 缓存均已清空（注：`/etc/dros-root-only` 为首启根用户策略标记文件，属合法文件）。

---

## 6. Gate 4：实时 QEMU `aarch64` + `nandsim` 全链路验收

执行命令：

```bash
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-trixie-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --work-dir build/verify/qemu-trixie-hg5382a-c11 \
  --json
```

| 检查项 | 结果 | 实测值 |
| :--- | :---: | :--- |
| `pid1` | PASS | `systemd` |
| `overlay_mount` | PASS | SquashFS + UBIFS `compr=zstd` |
| `simulate_uboot_full_data` | PASS | 满盘 `rootfs_data` 自动缩容 `1480 -> 959 LEBs`（`182.1 -> 118.0 MiB`） |
| `avail_eraseblocks` | PASS | **`521`**（`64.1 MiB`，`>= 500`） |
| `services` | PASS | `systemd-networkd`/`ssh`/`nftables`/`dnsmasq` 全 `active`；端口 53 监听；IPv4/IPv6 转发 `= 1`；`NFT_DRYRUN_PASS` |
| `failed_units` / `pond_boot_unit` | PASS | `["pond@line0.service"]` / `failed:ex_config_78_no_restart`（`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`） |
| `dns` | PASS | 回环 `127.0.0.1:53` A 查询返回 `127.0.0.1` |
| `pon_tools` | PASS | `PON_SVC_ENABLED=enabled`、`POND_OK`、`PONCTL_OK`、`PONDCTL_LINK_OK`、`POND_EXIT=78` |
| `apt_hold` | PASS | `initramfs-overlay-ubi` `Pin-Priority: -1` |
| `fit_sysupgrade` | PASS | `fit.new` `424 LEBs`（`52.1 MiB`），`SYSUPGRADE_RC=0`，`APT_BACKUP=yes` |
| `rollback_roundtrip` | PASS | `RB1_RC=0` -> `v1`，`RB2_RC=0` -> `v2` |
| `reconcile_upper_version` | PASS | 保留配置 + `STALE_PURGED=yes` + `APT_PRESERVED=yes` |
| UBI `-EBUSY` 计数 / 残留挂载 | PASS | **0 条** / **0 个** |

关键控制台实录（`build/verify/qemu-trixie-hg5382a-c11/qemu-console.log`）：

```text
__BEGIN_SVCS__
SVC_systemd-networkd=active
SVC_ssh=active
SVC_nftables=active
SVC_dnsmasq=active
FAILED_UNITS=1
FAILED_LIST=pond@line0.service
HAS_PON_BIN=1
POND_SVC_ACTIVE=failed
POND_SVC_STATUS=78
POND_SVC_RESULT=exit-code
POND_SVC_NRESTARTS=0
DNS_PORT53=listening
IPV4_FWD=1
IPV6_FWD=1
NFT_DRYRUN_PASS
__RC_SVCS=0__

__BEGIN_PON__
HAS_PON=1
PON_SVC_ENABLED=enabled
POND_OK
PONCTL_OK
PONDCTL_LINK_OK
pond: no PON HAL/device 'pon0' appeared within 1s
POND_EXIT=78
__RC_PON=0__
```

---

## 7. 本轮验收捕获并修复的缺陷

| # | 阶段 | 根因 | 修复 |
| :---: | :--- | :--- | :--- |
| 1 | Gate 4 | `pond@line0.service` 在无 PON 硬件的 QEMU `virt` 中按设计等待超时后以 `78`（`EX_CONFIG`）退出；`RestartPreventExitStatus=78` 阻止重启但 systemd 仍将其记为 `failed`，触发 `qemu_verify.py` 原有 `FAILED_UNITS=0` 断言失败 | 保持 `pond@.service` 不加 `SuccessExitStatus=78`（避免实机屏蔽配置/驱动故障），更新 `tools/dros_build/qemu_verify.py` 的 `_evaluate_failed_units()`：仅在唯一失败单元为 `pond@line0.service` 且 `ExecMainStatus=78`、`Result=exit-code`、`NRestarts=0` 时放行，并新增 `test_qemu_failed_units_policy` 单测 |

> *历史说明*：早先 M1 `6.18.67` 验收中已修复的 10 项基建缺陷（`/images/kernel-1` 兼容、`overlay-ubi` `hwdb.bin` 剔除、`util-linux` `losetup` 防覆盖、满盘 `rootfs_data` 自动缩容、UBI `udevadm settle` 防 `-EBUSY` 等）均已在本轮延续并再次通过复验。

---

## 8. 后续实机验证事项

1. **实机验证待办**：在真实 FiberHome `HG5382A` / `HG5585F-CT` / `HG5585F-CU`（`pbs05/uboot-an758x`）上验证 `pond@line0.service` 实机光口发现、Stage-1 模式/SN 初始化与 epoch bounce、OMCI/OAM 协议栈互通、`fit-sysupgrade` 升级回滚以及 `factory` NVMEM 校准数据读取。步骤见 [07-flashing-and-operations.md](07-flashing-and-operations.md)。
2. **可选矩阵扩展**：本轮已完成 `trixie` × `fiberhome_hg5382a` 全量构建与 Gate 1–4 实测；其余 5 个矩阵组合（`hg5585f-ct/cu` × `trixie`/`bookworm` 与 `hg5382a` × `bookworm`）可按相同纯 C11 流程在 CI 或本地直接复用本内核 `.deb` 与 `pon-userspace_0.4.0-1_arm64.deb` 构建。
