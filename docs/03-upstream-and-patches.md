# 03. 二维版本矩阵与上游补丁追踪流水线

> **语言 / Language**：**简体中文** | [English](en/03-upstream-and-patches.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 二维正交构建矩阵（内核与发行版解耦）

Bifrost 构建矩阵定义为 **`Kernel Stream × Debian Suite × Board`**，利用 Linux 内核 ABI 稳定性实现跨发行版内核产物共享：

```text
                        Debian 13 (trixie)              Debian 12 (bookworm)
                    +-------------------------------+-------------------------------+
Linux 6.18 LTS      | [Tier-1 Enabled]              | [Tier-1 Enabled]              |
(linux-6.18.y)      | 复用同一份 6.18 kernel .deb   | 复用同一份 6.18 kernel .deb   |
                    +-------------------------------+-------------------------------+
Next Annual LTS     | [Tier-2 Slot: enabled=false]  | [Tier-2 Slot: enabled=false]  |
(e.g. linux-7.x.y)  | 未来官方发布新 LTS 后一键启用 | 复用同一份 next-lts .deb      |
                    +-------------------------------+-------------------------------+
```

- **去重收益**：当前激活 `6.18` × (`trixie`, `bookworm`) × 3 款机型共 **6 个固件镜像任务**，但仅需执行 **1 次** `airoha/an7581 @ 6.18` 内核与树外驱动 `.deb` 编译任务；未来开启 `next-lts` 后也仅需 **2 次**内核编译支撑 12 个镜像。
- **为什么不向后回移 `Linux 6.12 LTS`？**
  Airoha AN7581 的核心子系统（`airoha_npu`、`airoha_ppe` 硬件流表卸载、`pcs-airoha`、`en7581-nfc` 并行 NAND、`an7581-usb-phy`、`an7581-pcm`）在 `6.15–6.18+` 才陆续合入主线，且 `pbs05/mt76` 依赖较新的 `mac80211`/`page_pool` API。反向回移到 `6.12` 需要维护数万行高冲突补丁，风险与收益严重失衡；而 Debian Bookworm/Trixie 用户态均良好兼容 6.18+ 内核。因此流水线保留**完整的双内核扩展架构**，但采取**向前追踪（`6.18 LTS` + `next-lts` 预留槽）**策略。

---

## 2. 上游基线锁定与树外模块 `.deb` 化

所有外部上游集中锁定在仓库根目录 `upstreams.lock.yaml`：

| 上游标识 | 仓库来源 | 作用与产出 |
| :--- | :--- | :--- |
| `linux-6.18` | `git.kernel.org/.../stable/linux.git` (`linux-6.18.y`) | 主力 LTS 内核基线，通过原生 `make bindeb-pkg` 产出 `linux-image-*.deb` |
| `linux-next-lts` | `git.kernel.org/.../stable/linux.git` | 下一年度 LTS 向前追踪预留槽 |
| `ponwrt` | `pbs05/ponwrt` | 提取 `target/linux/airoha/dts`、`patches-6.18` 及 MT7916 NPU 固件定义 |
| `openwrt-pon-drivers` | `pbs05/openwrt-pon-drivers` | 树外编译 `airoha-pon-modules-<kver>.deb`（`airoha-xpon` + `paged-bosa`/`en7572`） |
| `airoha-mt76` | `pbs05/mt76` | 树外编译 `airoha-mt76-modules-<kver>.deb`，安装至 `/lib/modules/<kver>/updates/` 覆盖主线 `mt7915e`，满足 AN7581 MT7916 NPU RX 队列与 WED 卸载 |
| `openwrt-pon-userspace` | `pbs05/openwrt-pon-userspace` | 交叉编译 Rust 包 `airoha-pond`/`ponctl`，附加 5 行 `--config` 补丁默认读取 `/etc/pon/pon.conf` |
| `uboot-an758x` | `pbs05/uboot-an758x` | 引导与 UBI 分区契约参照（不在主构建中改写） |

> **关键依赖**：`airoha-xpon` 编译时依赖 `airoha-pon-frontends` 导出的符号表（`KBUILD_EXTRA_SYMBOLS`），因此在 `.deb` 构建阶段需先编 `airoha-pon-frontends` 再编 `airoha-xpon`，打包进同一个 `airoha-pon-modules-<kver>.deb`。

---

## 3. 三层有序零偏移（Zero-Fuzz）补丁队列

每个 SoC Target 按内核主分支划分独立补丁目录（如 `targets/airoha/an7581/patches/6.18/`），严格分三层按字典序应用：

```text
targets/airoha/an7581/patches/6.18/
├── 00-mainline-backports/   # 从更高主线版本预合入的稳定驱动补丁（随内核演进只减不增）
├── 10-upstream-ponwrt/      # 自动同步自 pbs05/ponwrt target/linux/airoha/patches-6.18/
│                            # 每枚补丁头部附带 X-Upstream-Commit: <sha> 溯源字段
└── 20-custom/               # Bifrost 自身极少量定制补丁（注意: 已砍掉 fitblk.c）
```

**零偏移规范**：
- 所有补丁必须能在目标内核基线上以 `git apply --check` 零 Fuzz、零 Offset 通过；
- 若出现仅行号漂移的情况，同步脚本自动执行刷新重新导出补丁，避免长期累积脏补丁。

---

## 4. 自动化上游追踪与变基同步流程（`bifrost_build.sync`）

1. **探测（Check）**：定期（GitHub Actions `upstream-sync.yml` 周度任务）或手动执行 `python3 -m bifrost_build upstream status`，对比 `upstreams.lock.yaml` 锁定 Commit 与远端 `kernel.org` / `pbs05/*` 最新状态，生成结构化变更报告。
2. **提取与清洗（Import & Sanitize）**：针对 `pbs05/ponwrt` 更新，自动提取 `dts/` 与 `patches-6.18/` 中属于 AN7581 的补丁文件（过滤无关 SoC 及 OpenWrt 专属构建胶水补丁），写入 `X-Upstream-Commit:` 与 `X-Upstream-Source:` 溯源头。
3. **隔离变基与已合入消重（Rebase & Dedupe）**：在独立 `git worktree` 中按 `00 -> 10 -> 20` 顺序对新小版本内核应用补丁：
   - 若某补丁命中 `git apply --reverse --check`（表明 Linux LTS 小版本已吸收该修复），自动标记为已合入并归档移除；
   - 若补丁可无冲突三方合并但存在上下文偏移，自动重生成零偏移补丁；
   - 若出现真实语义冲突，立即停止在冲突补丁，输出冲突文件与三方上下文摘要并提交 Draft PR 等待人工介入，绝不静默丢弃或强行模糊合入。

---

## 5. 四道 CI 自动化验证门禁

1. **Gate 1 — 配置与静态检查**：
   ```bash
   PYTHONPATH=tools python3 -m bifrost_build validate
   ruff check tools
   PYTHONPATH=tools pytest -v tools/tests
   shellcheck -s sh \
     packages/initramfs-overlay-ubi/hooks/overlay-ubi \
     packages/initramfs-overlay-ubi/scripts/bifrost-ubi \
     packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi \
     packages/initramfs-overlay-ubi/sbin/apt-restore-packages \
     packages/airoha-pon-userspace/libexec/pon-line-init \
     packages/fit-ubi-upgrade/sbin/fit-sysupgrade \
     features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook \
     tools/hw-probe/extract-voip-hw.sh
   ```
2. **Gate 2 — 内核与驱动编译**：交叉编译 `linux-image-*.deb`（`arm64`）、DTC 编译检查及树外 `openwrt-pon-drivers` / `pbs05/mt76` 编译校验。
3. **Gate 3 — 包完整性与双内存红线**：`mmdebstrap` 构建完成后校验 `dpkg --audit` 零破损依赖；封装 `.itb` 后调用 `verify_image_gates()` 强断言 **`.itb <= 58 MiB`** 且 **解压后 `Image <= 36 MiB`**。
4. **Gate 4 — 自动化 QEMU `nandsim` 验收**：运行 `python3 -m bifrost_build verify qemu --image <itb> --kernel <Image> --json`（`qemu-system-aarch64` + 256 MiB Parallel NAND 仿真），默认开启 `bifrost.nandsim_uboot_full_data=1`，自动核验 `PID 1 = systemd`、满盘 `rootfs_data` 首启自动缩容（`avail_eraseblocks >= 500`）、`systemd-networkd`/`ssh`/`nftables` 与 `nft -c`、`airoha-pond`/`ponctl`、`apt` `-1` 锁定、活体原子 `fit-sysupgrade`、双向 `--rollback`（`v2 -> v1 -> v2`）及 `reconcile_upper_version`。
