# 06. DROS 端到端验收报告（Debian 12 `bookworm` · 纯 C11 零 Rust 版）

> **语言 / Language**：**简体中文** | [English](en/06-acceptance-report.md) · [文档目录](README.md) · [项目主页](../README.md)

> **验收日期**：2027-01-02
> **验收结论**：**全部 4 道端到端验收门禁（Gate 1–4）100% 通过**（统一至 Debian 12 `bookworm` LTS、修复 Bookworm `glibc 2.36` ABI 与 `zramswap` `ALGO=zstd`、启用 `router-buttons` + `hwmon` + FIT `loadables = "rootfs"` + `initramfs` 内嵌 NPU 固件，并通过实时 QEMU `aarch64` `nandsim` 全链路验收）。
> **内核基线**：Linux `6.18.71-dros-an7581`（`arm64`，294 枚三层零偏移补丁，单内核 `.deb` 跨同平台全部板型复用）。
> **验证记录路径**：`build/verify/qemu-bookworm-hg5382a/qemu-console.log`。

---

## 1. 验收总览

| 门禁 | 验收内容 | 结果 | 关键指标 |
| :--- | :--- | :---: | :--- |
| **Gate 1** | 主机 C11 ASan/UBSan、`validate`、`ruff`、`pytest`、`shellcheck -s sh`、三层补丁 Zero-Fuzz 与文档/残留审计 | **PASS** | `pon-userspace` 与 `router-buttons` ASan/UBSan 0 警告 0 报错；`validate` OK（`1` 内核任务 / `3` 镜像任务）；`ruff` 0 错误；`pytest` **60/60** 通过；`shellcheck -s sh` 0 警告；**294/294** 补丁 0 fuzz 0 offset |
| **Gate 2** | 零 `pbs05` 与零 Rust 交叉构建、`GLIBC <= 2.36` ABI 门禁检查 | **PASS** | `pond` / `ponctl` / `router-buttond` 最高动态符号版本 **`GLIBC_2.34`**（`__isoc23_*` 归零）；`pon-userspace` `.deb` **67,162 B**，`router-buttons` `.deb` **6,948 B** |
| **Gate 3** | `fiberhome_hg5382a`（`bookworm`、`6.18`）FIT `.itb` 重建、双内存红线、`4096 B` 对齐与 SquashFS / `initramfs` 审计 | **PASS** | `.itb` **50,556,928 B（48.21 MiB）**，`≤ 58 MiB`（余量 **9.79 MiB**）；解压 `Image` **18,035,200 B（17.20 MiB）**，`≤ 36 MiB`；`loadables = "rootfs"`；4 组件 4 KiB 对齐；`initramfs` 内嵌 `en7581_npu_{data,rv32}.bin`（`hwdb.bin=0`）；`/etc/default/zramswap` 含 `ALGO=zstd`；零 Python 与禁用路径 |
| **Gate 4** | `dros_build verify qemu` 实时 `aarch64` `nandsim` 启动、`zram0`、退出码 `78` 验证、原子升级与双向回滚 | **PASS** | `PID 1 = systemd`；满盘 `rootfs_data` 自动缩容（`1480 -> 959 LEBs`，`avail_eraseblocks = 521`）；`zramswap.service` 成功启用 `248372k` `zstd` 交换空间；`router-buttons.service` 正常启动；`pond@line0.service` 唯一失败且 `ExecMainStatus=78` / `Result=exit-code` / `NRestarts=0`；`fit-sysupgrade`（`392 LEBs`）、双向 `--rollback`、`reconcile_upper_version` 全通过；`-EBUSY = 0` |

---

## 2. 上游基线与三层补丁队列（Zero-Fuzz）

| 组件 | 路径 / 来源 | 版本 / Commit / SHA256 |
| :--- | :--- | :--- |
| Linux `6.18.71` | `build/sources/linux-6.18.71.tar.xz` | 上游 `kernel.org` LTS 基线（`6.18` 流） |
| Debian `12` (`bookworm`) | `suites/bookworm/suite.yaml` | 唯一启用发行版（`debian_channel: lts`） |
| `openwrt/openwrt` | `upstreams.lock.yaml`（直接追踪） | `40216cca3332c8b60d73af2645280007caf796a6` |
| `openwrt/mt76` | `build/sources/airoha-mt76` | `467ae2e3f190`（`upstreams.lock.yaml` 锁定） |
| `linux-firmware` | `build/sources/linux-firmware/` | `20261224`（`airoha/en7581_npu_{data,rv32}.bin` 等） |
| `airoha-pon-modules` | 内化 `packages/airoha-pon-modules/` | `GPL-2.0-only`（见 `packages/airoha-pon-modules/ORIGIN.md`） |
| `airoha-npu-firmware` blobs | 内化 `packages/airoha-npu-firmware/blobs/` | `data`: `11013d49...b0e3a`；`rv32` 原厂: `d74aa2f8...08af` |
| `pon-userspace` | 内化纯 ISO C11 `packages/pon-userspace/` | `0.4.0-1`（无 Rust/Cargo，POSIX.1-2008，`GLIBC_2.34`） |
| `router-buttons` | 内化纯 ISO C11 `packages/router-buttons/` | `0.1.0-1`（`/usr/libexec/router-buttond`，无额外 CLI，`GLIBC_2.34`） |

三层补丁队列（`targets/airoha/an7581/patches/6.18/`）在干净解压的 `build/sources/linux-6.18.71.tar.xz` 基线上经 `dros_build upstream verify-patches` 验证：**`294` 枚补丁 zero fuzz, zero offset**（`00-mainline-backports`: 79，`10-openwrt-bsp`: 213，`20-custom`: 2）。

---

## 3. Gate 1：主机 C11 ASan/UBSan、静态检查与单测

- `make -C packages/pon-userspace clean test-asan`：**0 警告、0 ASan/UBSan 错误**（`test_core_hal` + `test_proto` 全通过）。
- `make -C packages/router-buttons clean test-asan`：**0 警告、0 ASan/UBSan 错误**（`test_router_buttons: PASS`）。
- `PYTHONPATH=tools python3 -m dros_build validate` -> `OK: validated DROS repository at /home/antigravity/eslizn/dros`。
- `PYTHONPATH=tools python3 -m dros_build matrix list --json` -> `1` 个内核任务（`6.18`）+ `3` 个 `bookworm` 镜像任务。
- `ruff check tools` -> `All checks passed!`。
- `shellcheck -s sh docker/entrypoint.sh tools/docker-build.sh` -> **0 警告 0 错误**。
- `PYTHONPATH=tools pytest -v tools/tests` -> **`60 passed`**（含拒绝已移除发行版的负向断言、`GLIBC_2.38` 门禁测试、`_GNU_SOURCE` 禁令及 `zramswap` `ALGO=zstd` 断言）。

---

## 4. Gate 2：内核与 `.deb` 产物清单（`GLIBC <= 2.34`）

### 4.1 内核与设备树产物（`build/kernel/artifacts/`）

| 文件 | 大小 (Bytes) | 大小 (MiB) | SHA256 | 校验说明 |
| :--- | ---: | ---: | :--- | :--- |
| `Image` | `18,035,200` | `17.20` | `b44bf0fc252478759ca6efdb821535ce0eeefa6ef0a09ab3d2c48233ac2c4a8d` | `≤ 36 MiB`（`37,748,736` B）PASS；已启 `CONFIG_HWMON=y` / `CONFIG_THERMAL_HWMON=y` |
| `Image.gz` | `7,242,413` | `6.91` | `fc2e7ef89d9d5a4860e4e1e071ca978ae4e415274ba462ea0b1bc1ca0f8232e4` | gzip 压缩内核 |
| `an7581-fiberhome-hg5382a.dtb` | `21,493` | `0.02` | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `FiberHome HG5382A` |
| `an7581-fiberhome-hg5585f-ct.dtb` | `24,248` | `0.02` | `14615a2e09329bf7fe302e67297828756e5182aef41590cfd1f27feb1b22c3ad` | `FiberHome HG5585F CT` |
| `an7581-fiberhome-hg5585f-cu.dtb` | `23,926` | `0.02` | `58f7f98be00159a02758534d860191bfe9c516b8b0d8be605d0026198a9d2b79` | `FiberHome HG5585F CU` |

### 4.2 `.deb` 产物清单（`build/debs/`）

| 文件 | 大小 (Bytes) | SHA256 | 说明 |
| :--- | ---: | :--- | :--- |
| `linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb` | `9,244,936` | `abfff9f87f40520cda7f6ac2691d3818158226d9976e2ce7d797261623761a34` | 单内核包（含 `hwmon`/`thermal` 监控），跨同平台板型复用 |
| `airoha-pon-modules_6.18.71-1_arm64.deb` | `48,476` | `8a63082bc261414026eea02fc139ed62136101c62c8fbf1159932969383febe9` | 4 枚 `.ko` + `A60993.elf.{pm,dm}` |
| `airoha-mt76-modules_6.18.71-1_arm64.deb` | `123,868` | `530dae081c80500df4f4f2cb7c561cfa61d8c9f990b275e2aace42921986875a` | 官方 `openwrt/mt76` + 本地 18 枚补丁（含 `hwmon`） |
| `airoha-en7581-npu-firmware_20261228-1_all.deb` | `72,932` | `3667e0ee2c825b02a5c5b7bca063ab73d7b5cc75000595f8dce3594e4e14f619` | EN7581 有线版 NPU 固件 |
| `airoha-en7581-mt7916-npu-firmware_20261228-5_all.deb` | `61,868` | `52bf86a5c4c8a924859b94cc15b6558f240e749785e396f1d491c3ef4cb23b7a` | MT7916 无线版 NPU 加固固件 |
| `pon-userspace_0.4.0-1_arm64.deb` | `67,162` | `e390a28119444557fafa50ac38cccb11906663a565d8c496b242dd8b89e50a12` | 纯 C11 POSIX.1-2008（`GLIBC_2.34`、`__isoc23_* = 0`） |
| `router-buttons_0.1.0-1_arm64.deb` | `6,948` | `33802e31b39d485a3d24c7d3df60a70d1be2ea36d1e36dc61d294fbabf73a9ad` | 纯 C11 物理 Reset 孔守护进程（`GLIBC_2.34`） |
| `initramfs-overlay-ubi_0.1.0_all.deb` | `6,614` | `f43d1fddedcd5a44f94c02dc8e49ff151ee55599c0d308761b53050530d96a2d` | `PREREQ="udev"`、剔除 `hwdb.bin`、内嵌 NPU 固件、满盘缩容 |
| `fit-ubi-upgrade_0.1.0_all.deb` | `3,490` | `2b466cce8f889cbd2b89393f08083daad64b0d0421c67b0111e98fad4d80f997` | `ubirename` 原子交换与 `--rollback` |

### 4.3 `GLIBC` ABI 核验（`aarch64-linux-gnu-objdump -T`）

| 二进制 | 大小 (Bytes) | 最高 `GLIBC` 符号版本 | `__isoc23_*` 计数 |
| :--- | ---: | :--- | :---: |
| `/usr/sbin/pond` | `198,648` | `GLIBC_2.34`（兼容 Bookworm `2.36`） | **0** |
| `/usr/sbin/ponctl` | `67,576` | `GLIBC_2.34`（兼容 Bookworm `2.36`） | **0** |
| `/usr/libexec/router-buttond` | `67,496` | `GLIBC_2.34`（兼容 Bookworm `2.36`） | **0** |

---

## 5. Gate 3：FIT `.itb` 重建与 `initramfs` / SquashFS 审计

### 5.1 镜像组成与 SHA256（`out/dros-bookworm-6.18-fiberhome_hg5382a.itb`）

| 项目 | 偏移 / 参数 | 大小 (Bytes / MiB) | SHA256 | 门禁结果 |
| :--- | :--- | ---: | :--- | :--- |
| 整包 `.itb` | `load/entry = 0x8c000000`、`loadables = "rootfs"` | `50,556,928`（`48.21 MiB`） | `e8a3e5884e5ebce855481d5c5582676e73010f14c08031621fa737fc15399cde` | `≤ 58.00 MiB`（余量 **`9.79 MiB`**）PASS |
| `/images/kernel-1`（`gzip`） | `pos = 4,096`（`mod 4096 = 0`） | `7,242,413`（`6.91 MiB`） | `fc2e7ef89d9d5a4860e4e1e071ca978ae4e415274ba462ea0b1bc1ca0f8232e4` | 解压 `Image` `18,035,200` B（`17.20 MiB ≤ 36 MiB`）PASS |
| `/images/fdt-1` | `pos = 7,249,920`（`mod 4096 = 0`） | `21,493`（`0.02 MiB`） | `8cfb4c9cde6a3a1f8097a21b90c1ba6630dcd8675d1f0220351c73a5e52b381b` | `fiberhome,hg5382a` PASS |
| `/images/ramdisk-1` | `pos = 7,274,496`（`mod 4096 = 0`） | `4,241,016`（`4.04 MiB`） | `62cae0567212ae9dc242ac551d951f8b925b6f068e29c49ba07bb923b491f6fb` | `hwdb.bin=0`、`udevadm=1`、真实 `losetup`（`133,384 B`）、内嵌 `en7581_npu_{data,rv32}.bin` PASS |
| `/images/rootfs` | `pos = 11,517,952`（`mod 4096 = 0`） | `39,038,976`（`37.23 MiB`） | `8a7ba1642afc174c530bab5c65965d4196a0036c128b00b38517cc089daf7212` | 4096 B 对齐 PASS |

### 5.2 SquashFS `unsquashfs -ll` 审计（5,566 行）

- **必备文件齐备**：`/etc/default/zramswap`（`ALGO=zstd`、`PERCENT=50`、`PRIORITY=100`）、`/usr/sbin/pond`（`198,648 B`）、`/usr/sbin/ponctl`（`67,576 B`）、`/usr/bin/pondctl -> ../sbin/ponctl`、`/usr/libexec/router-buttond`（`67,496 B`）、`/etc/pon/pon.conf`（`0640`）、`/usr/lib/systemd/system/pond@.service`、`/usr/lib/systemd/system/router-buttons.service`、`multi-user.target.wants` 自启软链、4 枚 `airoha-pon-modules` `.ko`、`A60993.elf.{pm,dm}`、`en7581_npu_*`、`/etc/image-id`（`bookworm-6.18-fiberhome_hg5382a-20270102T010853Z`）、`/usr/sbin/fit-sysupgrade`。
- **按板分流精确**：有线 `hg5382a` 中零 `MT7916` 固件、零 `mt7915e.ko`、零 `hostapd`。
- **禁项清零**：零 `/usr/bin/python3`、零 `/usr/lib/python3`、零 `/etc/dros/`、零 `/etc/config/`、零 `/etc/board.json`、零 `/etc/airoha-pon/`、零旧 `airoha-pond`/`airoha-ponctl`/`pon-line-init`；`/boot/{vmlinuz,initrd.img}-*` 与 APT `.deb` 缓存均已清空。

---

## 6. Gate 4：实时 QEMU `aarch64` + `nandsim` 全链路验收

执行命令：

```bash
PYTHONPATH=tools python3 -m dros_build verify qemu \
  --image out/dros-bookworm-6.18-fiberhome_hg5382a.itb \
  --kernel build/kernel/artifacts/Image \
  --work-dir build/verify/qemu-bookworm-hg5382a \
  --json
```

| 检查项 | 结果 | 实测值 |
| :--- | :---: | :--- |
| `pid1` | PASS | `systemd`（Debian GNU/Linux 12 `bookworm`） |
| `overlay_mount` | PASS | SquashFS + UBIFS `compr=zstd` |
| `simulate_uboot_full_data` | PASS | 满盘 `rootfs_data` 自动缩容 `1480 -> 959 LEBs`（`182.1 -> 118.0 MiB`） |
| `avail_eraseblocks` | PASS | **`521`**（`64.1 MiB`，`>= 500`） |
| `zramswap` / `router-buttons` | PASS | `zram0` 挂载 `248372k` 交换空间（`Priority:100`）；`router-buttons.service` 启动成功 |
| `services` | PASS | `systemd-networkd`/`ssh`/`nftables`/`dnsmasq` 全 `active`；端口 53 监听；IPv4/IPv6 转发 `= 1`；`NFT_DRYRUN_PASS` |
| `failed_units` / `pond_boot_unit` | PASS | `["pond@line0.service"]` / `failed:ex_config_78_no_restart`（`ExecMainStatus=78`, `Result=exit-code`, `NRestarts=0`） |
| `dns` | PASS | 回环 `127.0.0.1:53` A 查询返回 `127.0.0.1` |
| `pon_tools` | PASS | `PON_SVC_ENABLED=enabled`、`POND_OK`、`PONCTL_OK`、`PONDCTL_LINK_OK`、`POND_EXIT=78` |
| `apt_hold` | PASS | `initramfs-overlay-ubi` `Pin-Priority: -1` |
| `fit_sysupgrade` | PASS | `fit.new` `392 LEBs`（`48.2 MiB`），`SYSUPGRADE_RC=0`，`APT_BACKUP=yes` |
| `rollback_roundtrip` | PASS | `RB1_RC=0` -> `v1`，`RB2_RC=0` -> `v2` |
| `reconcile_upper_version` | PASS | 保留配置 + `STALE_PURGED=yes` + `APT_PRESERVED=yes` |
| UBI `-EBUSY` 计数 / 残留挂载 | PASS | **0 条** / **0 个** |

关键控制台实录（`build/verify/qemu-bookworm-hg5382a/qemu-console.log`）：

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
| 1 | Gate 4 (`bookworm`) | Ubuntu 24.04 交叉编译器在 `_GNU_SOURCE` 下自动开启 ISO C23 重定向，导致 `pond` / `ponctl` 链接 `GLIBC_2.38` 符号（`__isoc23_strtoul`、`__isoc23_sscanf`），在 Debian 12 `bookworm`（`glibc 2.36`）上启动报错（退出码 `1` 并循环重启） | 将 `pond.c`、`hal_linux_xpon.c`、`pkt_sock.c` 切换为 `_POSIX_C_SOURCE 200809L` + `_DEFAULT_SOURCE`，`pond.c` 的 `ppoll` / `accept4` 改用 `pselect` + `accept`/`fcntl`（最高降至 `GLIBC_2.34`）；在 `tools/dros_build/packages_deb.py` 加入 `verify_max_glibc_version()`（硬上限 `GLIBC_2.36`）并补充回归单测 |
| 2 | Gate 4 (`bookworm`) | Debian 12 `zram-tools` 的 `/usr/sbin/zramswap` 默认 `ALGO=lz4`，而内核仅启用 `CONFIG_ZRAM_BACKEND_ZSTD=y`（`CONFIG_ZRAM_DEF_COMP="zstd"`），导致 `zramswap.service` 启动失败 | 新增 `features/router-core/rootfs/etc/default/zramswap`（`ALGO=zstd`、`PERCENT=50`、`PRIORITY=100`）随 `router-core` 覆盖安装，并补充回归单测 |

---

## 8. 后续实机验证事项

1. **实机验证待办**：在真实 FiberHome `HG5382A`（`pbs05/uboot-an758x`）刷入 `out/dros-bookworm-6.18-fiberhome_hg5382a.itb`，验证 `pond@line0.service` 光口发现与 OMCI/OAM 协议栈互通、`router-buttons.service` 物理 Reset 长按重置与电源灯闪烁、`hwmon` 温度读取、`fit-sysupgrade` 升级回滚以及 `factory` NVMEM 校准数据读取。步骤见 [07-flashing-and-operations.md](07-flashing-and-operations.md)。
2. **其余两款机型构建**：本轮已完成 `bookworm` × `fiberhome_hg5382a` 全量构建与 Gate 1–4 实测；其余 2 个矩阵组合（`fiberhome_hg5585f-ct`、`fiberhome_hg5585f-cu` × `bookworm`）可直接复用同一批内核 `.deb` 与纯 C11 用户态 `.deb`。
