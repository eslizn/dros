# 03. 二维版本矩阵与上游补丁追踪流水线

> **语言 / Language**：**简体中文** | [English](en/03-upstream-and-patches.md) · [文档目录](README.md) · [项目主页](../README.md)

## 1. 二维正交构建矩阵（内核与发行版解耦）

DROS 构建矩阵定义为 **`Kernel Stream × Debian Suite × Board`**，利用 Linux 内核 ABI 稳定性实现跨发行版内核产物共享：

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
  Airoha AN7581 的核心子系统（`airoha_npu`、`airoha_ppe` 硬件流表卸载、`pcs-airoha`、`en7581-nfc` 并行 NAND、`an7581-usb-phy`、`an7581-pcm`）在 `6.15–6.18+` 才陆续合入主线，且 `openwrt/mt76`（含 AN7581 NPU/WED 补丁集）依赖较新的 `mac80211`/`page_pool` API。反向回移到 `6.12` 需要维护数万行高冲突补丁，风险与收益严重失衡；而 Debian Bookworm/Trixie 用户态均良好兼容 6.18+ 内核。因此流水线保留**完整的双内核扩展架构**，但采取**向前追踪（`6.18 LTS` + `next-lts` 预留槽）**策略。

---

## 2. 上游基线锁定、追踪策略与树外模块 `.deb` 化

所有外部上游集中锁定在仓库根目录 `upstreams.lock.yaml`，并由顶层 `tracking_policy` 控制内核追踪策略（**默认 `latest-lts`：只追踪最新活跃 Linux LTS，不追踪非 LTS 的 `stable`/`mainline`**，同时支持按需切换）：

| `tracking_policy.kernel_channel` | 行为说明 | 适用场景 |
| :--- | :--- | :--- |
| **`latest-lts`（默认）** | 仅筛选 `kernel.org/releases.json` 中 `moniker: "longterm"` 且非 EOL 的最新分支（如忽略 `7.4` `mainline` / `7.3.11` `stable`，选中 `6.18.71`） | 生产推荐默认策略 |
| `pinned-lts` | 锁定到指定 LTS 分支（配合 `target_stream`，如 `"6.18"`） | 稳定发布期延迟跨大版本升级 |
| `stable` | 显式允许追踪 `kernel.org` 非 LTS `stable` 分支 | 临时验证最新驱动特性 |
| `mainline` | 显式允许追踪最新主线内核 | 前沿硬件预研 |
| `pinned` | 冻结至精确版本号（配合 `target_version`，如 `"6.18.67"`） | 故障复现或定制锁版 |

常用检查与切换命令：
```bash
# 按当前策略检查 kernel.org 与上游远端更新（默认 latest-lts）
PYTHONPATH=tools python3 -m dros_build upstream check

# 临时按其他通道预览，不改动锁文件
PYTHONPATH=tools python3 -m dros_build upstream check --channel stable --no-git-remotes

# 调整追踪策略（可选加 --sync-lock 同步写入 version/tarball_url/sha256）
PYTHONPATH=tools python3 -m dros_build upstream configure --channel pinned-lts --stream 6.18
PYTHONPATH=tools python3 -m dros_build upstream configure --channel latest-lts --clear-stream --sync-lock
```

> `validate` 会强制校验：当 `kernel_channel` 为 `latest-lts` 或 `pinned-lts` 时，所有启用的 `kernel-base` 上游条目必须声明 `channel: longterm`，防止误跟进非 LTS 内核。

| 上游标识 | 仓库来源 | 作用与产出 |
| :--- | :--- | :--- |
| `linux-6.18` | `git.kernel.org/.../stable/linux.git` (`linux-6.18.y`, 当前 `6.18.71`) | 主力 LTS 内核基线，通过 `make modules_install INSTALL_MOD_STRIP=1` + `dpkg-deb -Zxz` 封装 `linux-image-*.deb` |
| `linux-next-lts` | `git.kernel.org/.../stable/linux.git` | 下一年度 LTS 向前追踪预留槽（仅当 `kernel.org` 宣布新 `longterm` 分支后启用） |
| `openwrt` | `openwrt/openwrt` (`main` @ `40216cca3332`) | 通用 6.18 补丁与基础 AN7581 补丁/DTS 直接上游（164 个同源补丁 + 27 个共享 DTS，仅作上游参照） |
| `ponwrt` | `pbs05/ponwrt` (`master` @ `c2dec6dfb812`) | `openwrt/openwrt` 之上的 PON/烽火增量层（仅 `sync-ponwrt` 时按需克隆；日常构建仅按 SHA256 单文件拉取 2 个 MT7916 NPU 固件，3 个加固脚本已内化至 `packages/airoha-npu-firmware/tools/`） |
| `openwrt-pon-drivers` | `pbs05/openwrt-pon-drivers` | 树外编译 `airoha-pon-modules-<kver>.deb`（`airoha-xpon` + `paged-bosa`/`en7572`） |
| `airoha-mt76` | `openwrt/mt76` (`467ae2e3f190`) + 本地 18 枚补丁 | 直接追踪官方 `openwrt/mt76`，叠加 `packages/airoha-mt76-modules/patches/`（17 个 AN7581 MT7916 NPU/WED 补丁 + Linux 6.18 兼容补丁）编译至 `/lib/modules/<kver>/updates/` |
| `openwrt-pon-userspace` | `pbs05/openwrt-pon-userspace` | 交叉编译 Rust 包 `airoha-pond`/`ponctl`，附加 5 行 `--config` 补丁默认读取 `/etc/airoha-pon/pon.conf` |
| `linux-firmware` | `git.kernel.org/.../firmware/linux-firmware.git` (`release-tag`: `20261224`) | 按官方 `YYYYMMDD` Tag 追踪，提供经 SHA256 校验的 EN7581 NPU 基础固件与 MT7916 Wi-Fi 6 固件 |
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
└── 20-custom/               # DROS 自身极少量定制补丁（注意: 已砍掉 fitblk.c）
```

**零偏移规范**：
- 所有补丁必须能在目标内核基线上以 `git apply --check` 零 Fuzz、零 Offset 通过；
- 若出现仅行号漂移的情况，同步脚本自动执行刷新重新导出补丁，避免长期累积脏补丁。

---

## 4. 自动化上游追踪与变基同步流程（`dros_build.sync`）

1. **探测（Check）**：定期（GitHub Actions `upstream-sync.yml` 周度任务）或手动执行 `python3 -m dros_build upstream check`，按 `tracking_policy` 对比 `upstreams.lock.yaml` 锁定版本与 `kernel.org/releases.json`（默认仅筛选 `longterm`）及直接上游远端最新提交，生成结构化变更报告。
2. **提取与清洗（Import & Sanitize）**：针对 `pbs05/ponwrt` 更新，自动提取 `dts/` 与 `patches-6.18/` 中属于 AN7581 的补丁文件（过滤无关 SoC 及 OpenWrt 专属构建胶水补丁），写入 `X-Upstream-Commit:` 与 `X-Upstream-Source:` 溯源头。
3. **隔离变基与已合入消重（Rebase & Dedupe）**：在独立 `git worktree` 中按 `00 -> 10 -> 20` 顺序对新小版本内核应用补丁：
   - 若某补丁命中 `git apply --reverse --check`（表明 Linux LTS 小版本已吸收该修复），自动标记为已合入并归档移除；
   - 若补丁可无冲突三方合并但存在上下文偏移，自动重生成零偏移补丁；
   - 若出现真实语义冲突，立即停止在冲突补丁，输出冲突文件与三方上下文摘要并提交 Draft PR 等待人工介入，绝不静默丢弃或强行模糊合入。

---

## 5. 四道 CI 自动化验证门禁

1. **Gate 1 — 配置与静态检查**：
   ```bash
   PYTHONPATH=tools python3 -m dros_build validate
   ruff check tools
   PYTHONPATH=tools pytest -v tools/tests
   shellcheck -s sh \
     packages/initramfs-overlay-ubi/hooks/overlay-ubi \
     packages/initramfs-overlay-ubi/scripts/dros-ubi \
     packages/initramfs-overlay-ubi/scripts/local-bottom/overlay-ubi \
     packages/initramfs-overlay-ubi/sbin/apt-restore-packages \
     packages/airoha-pon-userspace/libexec/pon-line-init \
     packages/fit-ubi-upgrade/sbin/fit-sysupgrade \
     features/wifi-mt7916-wed/rootfs/usr/libexec/nft-flowtable-wlan-hook \
     tools/hw-probe/extract-voip-hw.sh \
     docker/entrypoint.sh \
     tools/docker-build.sh
   ```
2. **Gate 2 — 内核与驱动编译**：交叉编译 `linux-image-*.deb`（`arm64`）、DTC 编译检查及树外 `openwrt-pon-drivers` / `openwrt/mt76` 编译校验。
3. **Gate 3 — 包完整性与双内存红线**：`mmdebstrap` 构建完成后校验 `dpkg --audit` 零破损依赖；封装 `.itb` 后调用 `verify_image_gates()` 强断言 **`.itb <= 58 MiB`** 且 **解压后 `Image <= 36 MiB`**。
4. **Gate 4 — 自动化 QEMU `nandsim` 验收**：运行 `python3 -m dros_build verify qemu --image <itb> --kernel <Image> --json`（`qemu-system-aarch64` + 256 MiB Parallel NAND 仿真），默认开启 `dros.nandsim_uboot_full_data=1`，自动核验 `PID 1 = systemd`、满盘 `rootfs_data` 首启自动缩容（`avail_eraseblocks >= 500`）、`systemd-networkd`/`ssh`/`nftables` 与 `nft -c`、`airoha-pond`/`ponctl`、`apt` `-1` 锁定、活体原子 `fit-sysupgrade`、双向 `--rollback`（`v2 -> v1 -> v2`）及 `reconcile_upper_version`。
