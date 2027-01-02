# 07. 实机刷机、日常运维与故障回滚指南

> **语言 / Language**：**简体中文** | [English](en/07-flashing-and-operations.md) · [文档目录](README.md) · [项目主页](../README.md)

> [!WARNING]
> 刷写光猫固件存在变砖或丢失唯一校准数据的风险。操作前请务必**完整备份原厂全闪存及 `factory` 分区**，并确认设备硬件批次与闪存颗粒型号。

---

## 1. 刷机前硬件检查与原厂备份

### 1.1 闪存颗粒核查（重要）
- **FiberHome `HG5382A` 特别警示**：部分批次搭载 Winbond `W29N02KVSIAF` Parallel NAND 颗粒。刷写 `pbs05/uboot-an758x` 引导前，必须先通过原厂 Telnet/串口确认闪存 ID 与所用 BL2/U-Boot 版本兼容，切勿盲刷不匹配的引导文件。
- **确认网口**：进入 `uboot-an758x` Web 恢复页时，请将电脑网线插入千兆 LAN 口（`lan2`–`lan4`），避免首次刷机时插在外部 2.5G 口上导致无法访问恢复页。

### 1.2 全分区备份与 `factory` 转换
1. 参考 [pbs05/an758x-stock2ubi](https://github.com/pbs05/an758x-stock2ubi) 在原厂系统中完整备份全部 MTD 分区与 UBI 卷（尤其是 `factory`、`bl2` 与原厂编程器备份）。
2. 烽火设备原厂 `factory` 备份必须先用 [pbs05/fiberhome-factory](https://github.com/pbs05/fiberhome-factory) 转换为 1 MiB 标准 UBI `factory` 卷格式（包含光功率校准 `0x0000`、MT7916 EEPROM `0x1000`、基础 MAC `0x2000` 与 PON SN `0x2010`）。

---

## 2. 通过 `uboot-an758x` Web 恢复页刷入 DROS

1. **进入恢复模式**：设备上电约 1 秒后按住 **Reset** 键，电脑静态 IP 设为 `192.168.0.2/24`（或开启 DHCP 获取），浏览器访问 `http://192.168.0.1/`。
2. **首次迁移布局（仅从原厂首次刷入时执行）**：
   - 执行 **Rebuild UBI / 重建 UBI**；
   - 写入对应机型的 `*-bl31-u-boot.fip`；
   - 将转换后的 1 MiB 校准数据恢复至 **`factory`** UBI 卷。
3. **选择匹配的 `.itb` 固件上传刷写**：
   - `HG5382A` → `dros-<suite>-6.18-fiberhome_hg5382a.itb`（`loadaddr=0x8c000000`，纯有线 NPU 固件）
   - `HG5585F-CT`（含 2.5G 口） → `dros-<suite>-6.18-fiberhome_hg5585f-ct.itb`（`loadaddr=0x8a000000`，MT7916 WED NPU 固件）
   - `HG5585F-CU`（全千兆） → `dros-<suite>-6.18-fiberhome_hg5585f-cu.itb`（`loadaddr=0x8a000000`，MT7916 WED NPU 固件）
   - 在 **Install system / 刷写系统** 中上传对应 `.itb`，等待校验写入完成（严禁断电），点击 **Boot system / 启动系统**。
4. **首启自动预留 `64 MiB` 原子升级空间**：
   - `uboot-an758x` 首次创建 `rootfs_data` 动态卷时会占满全部剩余空间（此时为未格式化空白卷）；
   - DROS 的 `initramfs`（`overlay-ubi`）在检测到空白 `rootfs_data` 且剩余未分配 LEB 不足 `64 MiB` 时，会**自动删除并按预留 `64 MiB` 空间重建 `rootfs_data`**，再格式化为 `UBIFS (compr=zstd)`，确保日后支持免进 U-Boot 的在线原子 `fit-sysupgrade` 与 `--rollback`！

---

## 3. 首日接入与核心配置（原生 Debian FHS）

### 3.1 登录与默认网络
- `br-lan` 默认地址为 **`192.168.1.1/24`**，由 `systemd-networkd` 提供内置 DHCPv4、IPv6 RA 与 **DHCPv6 前缀委派（`DHCPPrefixDelegation=yes`）**，并由 `dnsmasq.service`（`dnsmasq-base`）在 `br-lan` / `lo` 的 53 端口提供 DNS 缓存与转发（上游 DNS 随 PPPoE `usepeerdns` 或 `systemd-networkd` `networkd-resolvconf` 自动同步，PPPoE 在线期间自动避让防误清，断线后自动恢复；也可在 `/etc/dnsmasq.d/*.conf` 自定义）。
- **SSH 登录**：
  - 构建时若设置了环境变量 `SSH_AUTHORIZED_KEYS`：使用对应私钥登录 `root@192.168.1.1`（密码登录已禁用）；
  - 未注入公钥时，使用隔离网线直连，执行 `ssh -tt root@192.168.1.1`，初始密码为空，首次登录强制改密，改完后重新连接。仅允许 `192.168.1.0/24` 客户端向 `192.168.1.1` 空密码首登。**同一 LAN 上其他人也可能抢先接管设备。** 从旧版升级会停用 admin，采用新镜像 root 凭据，SSH 主机密钥在设备首次启动时生成。
- 请保持 `20-br-lan.netdev` 中的 `MACAddressPolicy=none`，避免 `systemd-networkd` 伪造随机网桥 MAC 导致 Airoha NPU PPE 硬件卸载失效。

### 3.2 配置 xPON 光口注册（`/etc/pon/pon.conf`）
1. 编辑标准 INI 文件 `/etc/pon/pon.conf`，按当地运营商填写 `[line.line0]` 中的 `mode`（`xgpon`、`xgspon`、`epon-10g-1g` 或 `epon-10g-10g`）、`serial_number`、`registration_id`，以及 `[omci.line0]` / `[oam.line0]` 中的 `loid`、`loid_password` 等参数（留空字段自动按硬件与 `/etc/os-release` 推导，最终兜底 `"DROS"`）。
2. 光猫机型（启用 `pon-core` + `pon-airoha-xpon`）默认已开机启用 `pond@line0.service`；修改配置后重启生效：
   ```sh
   systemctl restart pond@line0
   journalctl -u pond@line0 -f
   ```
   > `pond` 内置原生 Stage-1 初始化与条件 Epoch Bounce（无 shell 预启动脚本）：直接执行 `/usr/sbin/pond --config /etc/pon/pon.conf --line line0`，自动设置模式/身份、按有效模式选择 OMCI 或 OAM 并拉起控制网口；在无 PON 硬件环境（如 QEMU `virt`）中会干净返回退出码 `78`（`EX_CONFIG`）而不触发无限重启。
3. 查看光功率 DOM、注册与协议状态：
   ```sh
   ponctl show
   ponctl --device pon0 status
   ponctl protocol status --line line0
   ponctl protocol datapath --line line0
   ```
   > 亦可通过兼容软链 `pondctl status --line line0` / `pondctl datapath --line line0` / `pondctl events --line line0 --after 0` 查询守护进程 IPC 状态。

### 3.3 上网 VLAN、PPPoE / IPoE、IPv6-PD、Wi-Fi 6 AP 与硬件卸载
> 镜像已预置 `ppp@.service`（`pon-core` 下附带 `After=pond@line0.service` drop-in）、`/etc/ppp/peers/provider.example`、`30-ppp-ipv6.network`（在 `ppp*` 启用 `+ipv6` 时自动申请 RA 默认路由与 DHCPv6-PD 前缀并下发给 `br-lan`）以及 `pon0` VLAN 示例模板。

- **VLAN + PPPoE 拨号**（以常见上网 VLAN `41` 为例；若为 untagged 直通则跳过 VLAN 拷贝并将 `nic-pon0.41` 改为 `nic-pon0`）：
  ```sh
  mkdir -p /etc/systemd/network/20-pon0.network.d
  cp /etc/systemd/network/20-pon0-vlan.conf.example /etc/systemd/network/20-pon0.network.d/vlan.conf
  cp /etc/systemd/network/30-pon0.41.netdev.example /etc/systemd/network/30-pon0.41.netdev
  cp /etc/systemd/network/31-pon0.41.network.example /etc/systemd/network/31-pon0.41.network
  # 如运营商 VLAN 不是 41，同步修改上述三个文件中的接口名与 Id
  networkctl reload

  cp /etc/ppp/peers/provider.example /etc/ppp/peers/provider
  chmod 0640 /etc/ppp/peers/provider
  # 将 nic-wan 改为 nic-pon0.41，并填写宽带账号（保留 noauth、usepeerdns 与 +ipv6）
  # 在 /etc/ppp/chap-secrets 与 /etc/ppp/pap-secrets 中写入："宽带账号" * "宽带密码" *
  systemctl enable --now ppp@provider.service
  ```
- **IPoE / 动态 DHCP**：
  - 带 VLAN：按上一步拷贝三个 VLAN 示例文件后，取消 `31-pon0.41.network` 中 `DHCP=yes`、`IPv6AcceptRA=yes` 及 `[DHCPv6]` / `[IPv6AcceptRA]` 段的注释，执行 `networkctl reload`。
  - Untagged 直通：在 `/etc/systemd/network/20-pon0.network.d/dhcp.conf` 中添加 `[Network]` `DHCP=yes`、`IPv6AcceptRA=yes` 及 `[DHCPv6]` `WithoutRA=solicit`、`[IPv6AcceptRA]` `DHCPv6Client=always`，执行 `networkctl reload`。
- **启用 `HG5585F-CT/CU` 双频 Wi-Fi 6 AP（默认射频关闭）**：
  ```sh
  cp /etc/hostapd/wlan0.conf.example /etc/hostapd/wlan0.conf
  cp /etc/hostapd/wlan1.conf.example /etc/hostapd/wlan1.conf
  chmod 0600 /etc/hostapd/wlan0.conf /etc/hostapd/wlan1.conf
  # 编辑两个文件中的 country_code、ssid 与 wpa_passphrase（至少 8 位）
  systemctl enable --now hostapd@wlan0.service hostapd@wlan1.service
  ```
- **硬件卸载验证**：
  - 防火墙默认通过 `/etc/nftables.conf` 与 `/etc/nftables.d/10-pon0.nft` 启用有线口 `{ pon0, lan1, lan2, lan3, lan4 }` 的 `flowtable` `flags offload`（内置 PPPoE TCP MSS 钳制、DHCPv6 入站放行与 `icmpv6` 规则），并通过 `/etc/sysctl.d/20-router-forwarding.conf` 开启全局 IPv4/IPv6 转发；
  - `HG5585F` 已预置 `hostapd.service.d` / `hostapd@.service.d` drop-in 与 `12-wlan-mt7916.link`（锁定 `wlan0`/`wlan1` 名称及出厂 EEPROM MAC），`hostapd` 启动后会自动调用 `/usr/libexec/nft-flowtable-wlan-hook` 将活跃无线口并入硬件卸载流表。
  - 执行 `nft list flowtables` 确认所有预期网口均在表内。

### 3.4 在线 `apt` 装包、WireGuard / USB 备份 WAN 与内核保护
```sh
apt update && apt install -y tcpdump iperf3 wireguard-tools
```
- 得益于 `02compress-indexes` 与 `01nodoc`，`apt update` 索引落盘约 ~14 MiB，且新装包会自动剔除手册与本地化文档。
- 内核已预编 `CONFIG_WIREGUARD=m`、USB 网卡/4G-5G 手机共享备份 WAN 模块（`r8152`、`cdc_ether`、`cdc_ncm`、`rndis_host`）以及移动存储 `vfat`/`exfat`/`ntfs3` 模块，安装对应用户态工具即可直接使用。
- `00-hold-kernel` 已将 `linux-image-*`、`airoha-pon-modules`、`airoha-mt76-modules`、`initramfs-overlay-ubi` 锁定为 `Pin-Priority: -1`，防止在线 `apt upgrade` 破坏与 `fit` 卷内内核的一致性。

### 3.5 硬件温度与光模块监控
内核已内建 `CONFIG_HWMON=y` 与 `CONFIG_THERMAL_HWMON=y`（并裁剪了与板型无关的 `defconfig` `CONFIG_SENSORS_*` 驱动），支持开箱读取各板载温度传感器：

| 传感器来源 | 适用机型 | 读取方式 / 暴露节点 | 说明 |
| --- | --- | --- | --- |
| Airoha AN7581 SoC 主控（`cpu-thermal`） | 全部 3 款 | `/sys/class/thermal/thermal_zone0/temp` 与 `/sys/class/hwmon/hwmon*/temp1_input` | 已通过 `THERMAL_HWMON` 自动桥接到 `hwmon` |
| Airoha AN7581 CPU Die（`cpu-die-thermal`） | 全部 3 款 | `/sys/class/thermal/thermal_zone1/temp` 与 `/sys/class/hwmon/hwmon*/temp1_input` | 已通过 `THERMAL_HWMON` 自动桥接到 `hwmon` |
| MaxLinear GPY211C 2.5GbE PHY | `HG5382A`、`HG5585F-CT` | `/sys/class/hwmon/hwmon*/temp1_input` | `mxl-gpy` 内置 `hwmon`（自动选中 `CONFIG_POLYNOMIAL=y`） |
| MediaTek MT7916D Wi-Fi 6 | `HG5585F-CT`、`HG5585F-CU` | `/sys/class/hwmon/hwmon*/{temp1_input,temp1_crit,temp1_max,throttle1}` | `mt7915e` 加载且射频初始化后注册 |
| PON 光前端 / BOSA（DOM） | 全部 3 款 | `ponctl show` / `ponctl --device pon0 status` | 返回 `temperature_celsius` 及收发光功率 |

零依赖直接读取（`sysfs` 温度单位为毫摄氏度，除以 `1000` 即为 `°C`）：
```sh
for d in /sys/class/hwmon/hwmon*; do
  name=$(cat "$d/name" 2>/dev/null)
  for t in "$d"/temp*_input; do
    [ -r "$t" ] || continue
    raw=$(cat "$t")
    printf '%s (%s): %s.%03d C\n' "$name" "${t##*/}" "$((raw / 1000))" "$((raw % 1000))"
  done
done
ponctl show
```
如需 `sensors` 汇总输出，可按需安装 Debian 官方包：
```sh
apt update && apt install -y lm-sensors && sensors
```

---

## 4. 在线原子升级、即时回滚与出厂重置

### 4.1 常规在线升级（保留配置与白名单）
```sh
fit-sysupgrade /tmp/dros-bookworm-6.18-fiberhome_hg5382a.itb
reboot
```
- 写入前检查 `<= 58 MiB` 上限、板型 `compatible`、四个组件的范围和摘要，切换前对暂存卷做完整回读校验（摘要不等于发行者签名，仅使用可信镜像）。
- 将手动安装清单扣除镜像基线后保存至 `/var/backups/apt-manual.list`（即便通过保留 `rootfs_data` 的外部 `ubiupdatevol` 方式跨版本刷机，`overlay-ubi` 也会在清理旧上层前从 `dpkg/status` 自动提取手动安装的包列表）。
- 通过临时卷 `fit.new` 写入并在 `udevadm settle` 后执行 **`ubirename /dev/ubi0 fit fit.old fit.new fit`**，卷名切换为原子操作，并重试处理 `ubiblock` `-EBUSY`；
- 下次开机 `overlay-ubi` 检测到 `/etc/image-id` 变更后，自动保留 `/etc`、`/root`、`/home` 与 `/etc/sysupgrade.conf` 白名单路径，并清理旧 `upperdir` 的 `/usr`、`/lib`、`/var/lib/dpkg` 防止版本撕裂。如需恢复此前手动安装的软件包：
  ```sh
  apt-restore-packages
  ```

### 4.2 一键原子回滚（`--rollback`）
若新固件异常但仍可进入系统，可直接原子切回上一版 `fit.old`（无需重新下载镜像）：
```sh
fit-sysupgrade --rollback
reboot
```
> `--rollback` 会先读取并完整校验 `fit.old` 的板型与四个组件摘要，随后通过单次 `ubirename /dev/ubi0 fit fit.old fit.old fit` 原子互换 `fit` 与 `fit.old`（支持再次 `--rollback` 切回）。

### 4.3 物理 Reset 键恢复出厂、回收 `64 MiB` 预留空间
- **物理 Reset 孔恢复出厂（系统运行中，`router-buttons.service`）**：
  - **按住 `< 5` 秒**：电源指示灯（`*:power`）变为慢闪（`300ms` 亮 / `300ms` 灭），期间松开即取消并恢复常亮，不重启；
  - **按住 `>= 5` 秒**：守护进程校验 `/run/overlay` 为 `UBIFS` 后立即写入并 `fsync` `.factory-reset` 标志，电源灯切换为快闪（`50ms` 亮 / `50ms` 灭）；**看到快闪后松开 Reset 键**即可干净重启并回到刚刷完本系统的初始状态（松手后再重启可避免 `GPIO35` 持续拉低误入 U-Boot 恢复页；若持续卡住不松手，将在 `15` 秒自动重启）；
  - **重置范围**：彻底清空 `rootfs_data`（`/etc`、`/root`、`/home` 及手动 `apt` 安装包），保留 `bl2`、`fip`、`ubootenv*`、`factory`（MAC / 光校 / Wi-Fi EEPROM）与当前 `fit` 固件卷；若原盘为旧版满盘布局，启动时还会自动回收 `64 MiB` 原子升级预留空间。
  - **与开机恢复模式的区别**：**断电状态下按住 Reset 再通电**进入的是 `uboot-an758x` HTTP 刷机恢复页（`http://192.168.0.1/`），用于重刷 `.itb` 固件；**系统正常运行后长按 Reset `>= 5` 秒**才是恢复出厂设置。
  - **`HG5585F` Wi-Fi 物理按键**：`KEY_RFKILL` 由内核 `CONFIG_RFKILL_INPUT=y` 原生接管，无需额外用户态守护进程。
- **存量满盘设备回收 `64 MiB` 预留空间（命令行 / 恢复页备用）**：若设备早先由旧版 U-Boot 或外部工具把 `rootfs_data` 占满 100% 空间导致 `fit-sysupgrade` 提示 `insufficient free PEBs`：
  - **方式 A（清空所有用户数据）**：先离机备份，再执行 `touch /run/overlay/.factory-reset && sync && reboot`（或直接长按机身 Reset 孔 `>= 5` 秒至快闪后松开），重启完成后重新升级。暂存空间不足时，`fit-sysupgrade -n` 不再安排重置。
  - **方式 B（清空用户数据并重刷）**：`uboot-an758x` Web 恢复页（`http://192.168.0.1/`）在写入 `fit.new` 前会先删除 `rootfs_data`（**会清空所有用户配置与数据**），请务必先离机备份 `/etc`、`/root`、`/home`；常规保留配置的升级必须使用系统内 `fit-sysupgrade`。

---

## 5. VoIP 电话口（SLIC）离线逆向探测

在宿主机上对已解包的原厂烽火固件目录或原厂 `.dtb` 运行探测脚本，可快速定位板载 SLIC 芯片型号、SPI 片选与复位 GPIO：

```sh
./tools/hw-probe/extract-voip-hw.sh /path/to/unpacked-stock-rootfs
./tools/hw-probe/extract-voip-hw.sh /path/to/stock.dtb
```

后续硬件定义确认流程参见 [05-voip-fxs-roadmap.md](05-voip-fxs-roadmap.md)。

---

## 6. 发行包构建与校验（Tag / 手动触发）

仓库通过独立的 [`.github/workflows/release.yml`](../.github/workflows/release.yml)（默认最小权限 `contents: read`，仅末尾发布 Job 授予 `contents: write`）自动产出带上游版本号的可刷机发行资产：

- **复合版本号格式**：自动读取 Debian 镜像源点版本（如 `12.15`）与 `upstreams.lock.yaml` 内核版本（如 `6.18.71`）：
  - 有 DROS 版本：`v<dros_ver>-deb<deb>-k<kern>`（如 `v0.1.0-deb12.15-k6.18.71`、预发布 `v0.1.0-rc1-deb12.15-k6.18.71`）；
  - 无 DROS 版本：固定复用单个滚动 Git Tag **`latest`**，标题与资产文件名仍携带 `latest-deb12.15-k6.18.71`（更新时强推 `latest` 并清理旧版本残留资产）。
- **Tag 触发（`v*`）**：强制要求全部 3 个矩阵 `.itb`（`3` 款设备 × `bookworm`）通过 Gate 4 QEMU `nandsim` 验收。推送完整复合 Tag 时校验上游版本一致性；推送简短 Tag（如 `v0.1.0`）时 CI 自动创建复合 Tag 发版，并在发布完成后删除远端临时简短 Tag。
- **手动触发（`workflow_dispatch`）**：`release_tag` 留空即发布滚动 `latest`，默认发布模式为 `auto`（正式版发为公开 Release，预发布版与 `latest` 发为公开 Pre-release，另可选 `release` / `prerelease` / `draft` / `artifacts-only`）；支持按 `boards` / `suites` 筛选与应急 `skip_qemu`。
- **发行资产与本地校验**：包含带版本号的 `dros-<version>-<board>.itb`、`dros-debs-<version>-arm64.tar.gz`（确定性打包的自建内核与用户态 `.deb`）、`release-manifest.json`（含 `debian_version`、`kernel_version` 与全部上游快照）及 `SHA256SUMS`。下载后执行：
  ```sh
  sha256sum -c SHA256SUMS
  ```
- **本地组装**：可通过 `PYTHONPATH=tools python3 -m dros_build release tag --version v0.1.0` 预览复合版本号，并用 `PYTHONPATH=tools python3 -m dros_build release prepare --tag <tag> --version-label <label> --images-dir out --kernel-deb-dir build/debs/kernel --userspace-deb-dir build/debs/userspace --out-dir release-out` 在本地生成相同结构的发行目录（仅构建部分板型可加 `--allow-partial`）。
- **私有仓库提示**：若 GitHub 私有仓库的 Actions 分钟数/额度受限导致作业在 `0` step 内失败，请先在 GitHub Settings 检查 Actions 权限与计费额度，或接入 Self-hosted Runner。

