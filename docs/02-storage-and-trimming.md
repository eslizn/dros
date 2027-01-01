# 02. 闪存布局、内存红线与无损裁剪规范

> **语言 / Language**：**简体中文** | [English](en/02-storage-and-trimming.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 256 MiB Parallel NAND 与 UBI 卷契约

首期三款设备（`HG5382A`、`HG5585F-CT`、`HG5585F-CU`）均采用 **256 MiB 8-bit Parallel NAND**（PEB 大小 `128 KiB`，Page 大小 `2048 B`）。DROS 100% 沿用 `pbs05/uboot-an758x` 的分区与 UBI 卷命名契约：

```text
256 MiB Parallel NAND (nand0)
├── mtd0: bl2 (128 KiB, 0x00000000 - 0x00020000)   --> BL1 header (0x800) + TF-A BL2 preloader [严禁覆写]
└── mtd1: ubi (~255.8 MiB, 0x00020000 - End)       --> 扣除末尾 NAND BMT/坏块预留区
    ├── [vol: fip]         (static, 1 MiB)         --> TF-A BL31 + uboot-an758x (含 Web 恢复) [严禁覆写]
    ├── [vol: ubootenv]    (dynamic, ~124 KiB)     --> U-Boot 主环境变量 [严禁覆写]
    ├── [vol: ubootenv2]   (dynamic, ~124 KiB)     --> U-Boot 冗余环境变量 [严禁覆写]
    ├── [vol: factory]     (dynamic, 1 MiB)        --> BOSA 光校准 / MT7916 EEPROM / MAC / PON SN [严禁覆写]
    ├── [vol: fit]         (dynamic, ~49-55 MiB)   --> DROS 单包 FIT (.itb): Image.gz + DTB + initrd + SquashFS (上限 58 MiB)
    ├── [vol: rootfs_data] (dynamic, ~118 MiB)     --> UBIFS (compr=zstd) 可写覆盖层
    └── [unallocated LEBs] (~64 MiB 预留)           --> 供活体 fit-sysupgrade 暂存 fit.new 并原子切换
```

> **提示**：`uboot-an758x` Web 恢复刷机在写入临时卷 `fit.new` 前会先删除 `rootfs_data`（**会清空用户数据**），校验通过后再重命名为 `fit`；系统内 `fit-sysupgrade` 则利用预留的 `64 MiB` 未分配空间暂存 `fit.new`，经 `ubirename /dev/ubi0 fit fit.old fit.new fit` 原子切换并保留 `rootfs_data`，两者均不触碰 `bl2`、`fip`、`ubootenv*`、`factory`。首启检测到 U-Boot 创建的空白满盘 `rootfs_data` 时，DROS `initramfs` 会自动缩容以腾出该 `64 MiB` 预留空间。

---

## 2. 物理内存分布与双内存窗口硬门禁

根据 `targets/airoha/an7581` 对应的上游 `an7581.dtsi` 与 `uboot-an758x` 环境变量定义（`include/env/airoha/an758x-ubi.env`），AN7581 512 MiB DDR4 的关键保留与加载窗口如下：

```text
0x80000000 ┌──────────────────────────────┐
           │ atf@80000000 (2 MiB, no-map) │  TF-A BL31
0x84000000 ├──────────────────────────────┤
           │ npu_binary (10 MiB, no-map)  │  NPU RV32 固件与数据区
0x87000000 ├──────────────────────────────┤
           │ qdma0_buf (32 MiB, no-map)   │  QDMA0 硬件队列缓存
0x89000000 ├──────────────────────────────┤
           │ qdma1_buf (16 MiB, no-map)   │  QDMA1 硬件队列缓存
0x8a000000 ├──────────────────────────────┤  <-- HG5585F KERNEL_LOADADDR (96 MiB 至 $loadaddr)
0x8c000000 ├──────────────────────────────┤  <-- HG5382A KERNEL_LOADADDR (64 MiB 至 $loadaddr)
           │  [内核解压安全窗口]          │      硬门禁: 解压后裸 Image <= 36 MiB
0x90000000 ├──────────────────────────────┤  <-- U-Boot $loadaddr (FIT 读取/上传首地址)
           │  [FIT .itb 镜像缓存区]       │      硬门禁: 整包 .itb <= 58 MiB
0x94000000 ├──────────────────────────────┤  <-- U-Boot $verifyaddr (刷机 cmp.b 校验区)
           │  [U-Boot 校验比对区]         │
0xa0000000 └──────────────────────────────┘  512 MiB RAM 结束 (Linux 可用约 ~415 MiB)
```

### 双重 CI 硬门禁
`tools/dros_build/fit_image.py` 的 `verify_image_gates()` 在每次打包时强制断言：
1. **FIT `.itb` 总体积 `<= 58 MiB`（`60,817,408` B）**：`$verifyaddr - $loadaddr` = `0x04000000`（`64 MiB`），超过 `64 MiB` 会直接覆写校验区导致 U-Boot 刷机失败；留出 `6 MiB` 安全余量防止边界溢出。
2. **解压后裸内核 `Image` `<= 36 MiB`（`37,748,736` B）**：防止 `HG5382A` 在 `0x8c000000` 解压膨胀（含 BSS）时踩踏 `0x90000000` 处的 `ramdisk`/`fdt` 源数据。内核配置强制开启 `CONFIG_DEBUG_INFO_NONE=y`。

---

## 3. `mmdebstrap` 四级无损裁剪规范

为了在不破坏 `dpkg -V` 与在线 `apt` 装包能力的前提下压榨体积，根文件系统构建统一采用 `mmdebstrap --variant=apt`：

> **为什么使用 `--variant=apt`？** Debian 默认或 `important` 变体会拉入完整版 `perl`（未压缩约 28 MiB）及大量非必要工具；`--variant=apt` 仅安装 `Essential: yes` + `apt` + `gpgv`，随后再精确按 Feature 叠加 `systemd`、`udev`、`openssh-server` 等精选包。

### 四级持久化瘦身策略（随固件保留，在线 `apt` 同样生效）

1. **禁用弱依赖**（`/etc/apt/apt.conf.d/01norecommends`）：关闭 `Install-Recommends` 与 `Install-Suggests`。
2. **持久化文档/本地化剔除**（`/etc/dpkg/dpkg.cfg.d/01nodoc`）：通过 `path-exclude` 排除 `/usr/share/doc/*`（保留 `copyright` 满足开源许可证合规）、`/usr/share/man/*`、`/usr/share/info/*`、`/usr/share/locale/*`（保留 `C.UTF-8`）、`/usr/include/*` 及静态库 `*.a`。
3. **APT 压缩索引与语言精简**（`/etc/apt/apt.conf.d/02compress-indexes`）：开启 `Acquire::GzipIndexes "true";` 与 `APT::Acquire::Languages "none";`，将 `apt update` 索引落盘体积从 ~95 MiB 压缩至 **~14 MiB**，解析速度提升约 3 倍；镜像打包前清空 `/var/lib/apt/lists/*` 与 `/var/cache/apt/archives/*.deb`。
4. **`initramfs` 瘦身、闪存写保护与高压缩比文件系统**：
   - `packages/initramfs-overlay-ubi/hooks/overlay-ubi` 设置 `PREREQ="udev"` 并剔除未压缩约 `13.5 MiB` 的 `hwdb.bin`（同时在 `copy_exec` 前移除既有 BusyBox 硬链接以确保打入真实 `util-linux` `losetup`）；`trixie` 整包 `.itb` 因此再缩减约 `1.7 MiB`；
   - `journald` 配置 `Storage=volatile`、`RuntimeMaxUse=8M`（杜绝日志写穿 NAND）；
   - 开启 `CONFIG_ZRAM=m` 挂载压缩内存交换区，防止大包 `dpkg` 解包 OOM 且零闪存磨损；
   - SquashFS 参数：`mksquashfs -comp xz -b 256K -Xbcj arm -noappend`（ARM 指令流 BCJ 过滤显著提升压缩率）；
   - `rootfs_data` UBIFS 参数：`-o compr=zstd`。

---

## 4. 固件实测体积矩阵（FIT `.itb`，红线 `<= 58.00 MiB`）

以下为当前已通过 Gate 3/4 验收的全部 6 份生产镜像实测数据（裸 `Image` = `17.14 MiB`，满足 `<= 36.00 MiB` 红线）：

| 镜像（发行版 × 机型） | Kernel (`Image.gz`) + DTB | `initramfs.cpio.xz` | SquashFS (`rootfs`) | FIT `.itb` 总大小 | 距 `58 MiB` 余量 | `rootfs_data` / 预留区 |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| `bookworm` × `HG5382A` | `6.90 MiB` | `4.15 MiB` | `37.98 MiB` | **`49.04 MiB`** | `8.96 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `bookworm` × `HG5585F-CT` | `6.90 MiB` | `4.14 MiB` | `39.68 MiB` | **`50.73 MiB`** | `7.27 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `bookworm` × `HG5585F-CU` | `6.90 MiB` | `4.14 MiB` | `39.68 MiB` | **`50.73 MiB`** | `7.27 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5382A` | `6.90 MiB` | `6.17 MiB` | `39.95 MiB` | **`53.04 MiB`** | `4.96 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5585F-CT` | `6.90 MiB` | `6.16 MiB` | `41.73 MiB` | **`54.80 MiB`** | `3.20 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |
| `trixie` × `HG5585F-CU` | `6.90 MiB` | `6.16 MiB` | `41.73 MiB` | **`54.80 MiB`** | `3.20 MiB` | `~118 MiB` (`zstd`) + `64 MiB` |

> 各镜像的精确字节数、`/images/rootfs` 对齐偏移及 SHA256 见 [06. M1 端到端验收报告](06-acceptance-report.md)。

---

## 5. OverlayFS 跨版本升级防遮蔽（Upperdir Shadowing）设计

在可写 OverlayFS 上运行 `apt install` 后再整包刷入新版 SquashFS，存在经典的状态撕裂风险：旧 `upperdir` 中的 `/var/lib/dpkg/status` 或动态库会**完全遮蔽**新底座文件，导致程序崩溃或 `dpkg` 损坏；若在线 `apt upgrade` 升级了内核包，写入 `/boot` 的新内核也不会被 U-Boot 读取。

DROS 通过三重机制彻底根除该问题：

1. **APT 锁定内核层包**（`/etc/apt/preferences.d/00-hold-kernel`）：将 `linux-image-*`、`linux-headers-*`、`airoha-pon-modules`、`airoha-pon-modules-*`、`airoha-mt76-modules`、`airoha-mt76-modules-*`、`initramfs-overlay-ubi` 设为 `Pin-Priority: -1`（仅允许随 `fit-sysupgrade` 整包原子更新）。
2. **构建期唯一底座指纹（`/etc/image-id`）**：每次构建向 SquashFS 写入唯一的 `BUILD_ID`（如 `trixie-6.18-fiberhome_hg5382a-<timestamp>`）。
3. **`initramfs` 跨版本自动协调流程**（`scripts/local-bottom/overlay-ubi`）：
   - 对比 `/run/rom/etc/image-id` 与 `/run/overlay/upper/.base-image-id`；
   - **若一致**：正常挂载 OverlayFS（同版本小改动完全无损）；
   - **若不一致（检测到固件跨版本升级）**：
     1. 若存在旧 `upper/var/lib/dpkg/status` 或升级前由 `fit-sysupgrade` 生成的包列表，保留备份 `/var/backups/apt-manual.list`；
     2. 仅保留用户配置与数据目录：`/etc`（排除 `/etc/ld.so.cache` 与 `/etc/image-id`）、`/root`、`/home` 以及 `/etc/sysupgrade.conf` 中声明的白名单路径（若上层未修改则回退读取只读底座 `${rom}/etc/sysupgrade.conf`）；
     3. 清理旧 `upperdir` 中的 `/usr`、`/lib`、`/lib64`、`/bin`、`/sbin`、`/var/lib/dpkg`、`/var/lib/apt` 及 `/etc/ld.so.cache`，并将新 `image-id` 写入 `upper/.base-image-id`；
     4. 开机后用户如需恢复此前通过 `apt` 手动安装的第三方软件，只需执行一行 `apt-restore-packages`。
