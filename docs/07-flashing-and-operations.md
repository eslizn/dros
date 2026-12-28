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

## 2. 通过 `uboot-an758x` Web 恢复页刷入 Bifrost OS

1. **进入恢复模式**：设备上电约 1 秒后按住 **Reset** 键，电脑静态 IP 设为 `192.168.0.2/24`（或开启 DHCP 获取），浏览器访问 `http://192.168.0.1/`。
2. **首次迁移布局（仅从原厂首次刷入时执行）**：
   - 执行 **Rebuild UBI / 重建 UBI**；
   - 写入对应机型的 `*-bl31-u-boot.fip`；
   - 将转换后的 1 MiB 校准数据恢复至 **`factory`** UBI 卷。
3. **选择匹配的 `.itb` 固件上传刷写**：
   - `HG5382A` → `bifrost-<suite>-6.18-fiberhome_hg5382a.itb`（`loadaddr=0x8c000000`，纯有线 NPU 固件）
   - `HG5585F-CT`（含 2.5G 口） → `bifrost-<suite>-6.18-fiberhome_hg5585f-ct.itb`（`loadaddr=0x8a000000`，MT7916 WED NPU 固件）
   - `HG5585F-CU`（全千兆） → `bifrost-<suite>-6.18-fiberhome_hg5585f-cu.itb`（`loadaddr=0x8a000000`，MT7916 WED NPU 固件）
   - 在 **Install system / 刷写系统** 中上传对应 `.itb`，等待校验写入完成（严禁断电），点击 **Boot system / 启动系统**。
4. **首启自动预留 `64 MiB` 原子升级空间**：
   - `uboot-an758x` 首次创建 `rootfs_data` 动态卷时会占满全部剩余空间（此时为未格式化空白卷）；
   - Bifrost 的 `initramfs`（`overlay-ubi`）在检测到空白 `rootfs_data` 且剩余未分配 LEB 不足 `64 MiB` 时，会**自动删除并按预留 `64 MiB` 空间重建 `rootfs_data`**，再格式化为 `UBIFS (compr=zstd)`，确保日后支持免进 U-Boot 的在线原子 `fit-sysupgrade` 与 `--rollback`！

---

## 3. 首日接入与核心配置（原生 Debian FHS）

### 3.1 登录与默认网络
- `br-lan` 默认地址为 **`192.168.1.1/24`**，并已启用 `systemd-networkd` 内置 DHCPv4 服务。
- **SSH 登录**：
  - 构建时若设置了环境变量 `SSH_AUTHORIZED_KEYS`：使用对应私钥登录 `admin@192.168.1.1`（密码登录已禁用）；
  - 未注入公钥时：默认账号 `admin`，初始密码 `bifrost`，**首次 SSH 或串口登录时强制修改密码**（`chage -d 0`），`sudo` 提权至 `root`。
- 请保持 `20-br-lan.netdev` 中的 `MACAddressPolicy=none`，避免 `systemd-networkd` 伪造随机网桥 MAC 导致 Airoha NPU PPE 硬件卸载失效。

### 3.2 配置 xPON 光口注册（`/etc/pon/pon.conf`）
1. 编辑 `/etc/pon/pon.conf`，按当地运营商填写模式（`xgpon`、`xgspon`、`epon-10g-1g` 或 `epon-10g-10g`）、`serial_number`、`registration_id`、`loid` / `loid_password` 等参数。
2. 启动并设为开机自启：
   ```sh
   sudo systemctl enable --now airoha-pond@line0
   sudo journalctl -u airoha-pond@line0 -f
   ```
   > 单元会自动按两阶段顺序执行：先运行 `/usr/libexec/pon-line-init line0`（调用 `ponctl` 配置线路模式/身份并拉起 `omci0`/`oam0`），再启动 `airoha-pond --config /etc/pon/pon.conf --line line0`。
3. 查看光功率与注册状态：
   ```sh
   sudo pondctl status --line line0
   sudo pondctl datapath --line line0
   ```

### 3.3 上网 VLAN 与 PPPoE 拨号
- **VLAN 子接口**（如常见宽带 VLAN 41）：在 `/etc/systemd/network/` 下新增 `30-pon0.41.netdev` 与 `31-pon0.41.network`（绑定 `pon0`），执行 `sudo networkctl reload`。
- **PPPoE**：按标准 Debian `ppp` 方式在 `/etc/ppp/peers/provider` 与 `/etc/ppp/chap-secrets` 配置宽带账号密码，使用 `pon provider` / `poff` 或启用 `ppp@provider.service`。
- **硬件卸载验证**：
  - 防火墙默认已通过 `/etc/nftables.conf` 启用有线口 `{ pon0, lan1, lan2, lan3, lan4 }` 的 `flowtable` `flags offload`（`ipv6-icmp` 使用内置关键字 `icmpv6`）；
  - `HG5585F` 的 `hostapd` 启动后调用 `/usr/libexec/nft-flowtable-wlan-hook wlan0 wlan1` 动态将无线口加入硬件卸载表（确保 `/etc/modprobe.d/mt7915e.conf` 含 `options mt7915e wed_enable=Y npu_enable=1`）。
  - 执行 `sudo nft list flowtables` 确认所有预期网口均在表内。

### 3.4 在线 `apt` 装包与内核保护
```sh
sudo apt update && sudo apt install -y tcpdump iperf3
```
- 得益于 `02compress-indexes` 与 `01nodoc`，`apt update` 索引落盘约 ~14 MiB，且新装包会自动剔除手册与本地化文档。
- `00-hold-kernel` 已将 `linux-image-*`、`airoha-pon-modules`、`airoha-mt76-modules`、`initramfs-overlay-ubi` 锁定为 `Pin-Priority: -1`，防止在线 `apt upgrade` 破坏与 `fit` 卷内内核的一致性。

---

## 4. 在线原子升级、即时回滚与出厂重置

### 4.1 常规在线升级（保留配置与白名单）
```sh
sudo fit-sysupgrade /tmp/bifrost-trixie-6.18-fiberhome_hg5382a.itb
sudo reboot
```
- 工具会强制校验 `<= 58 MiB` 上限、FIT `/images/kernel-1` 与 `/images/rootfs` 节点及设备树 `compatible` 字段（跨机型强刷会拒绝）；
- 升级前自动导出 `apt-mark showmanual` 至 `/var/backups/apt-manual.list`；
- 通过临时卷 `fit.new` 写入并在 `udevadm settle` 后执行 **`ubirename /dev/ubi0 fit fit.old fit.new fit`**，全程断电原子且不触发 `ubiblock` `-EBUSY`；
- 下次开机 `overlay-ubi` 检测到 `/etc/image-id` 变更后，自动保留 `/etc`、`/root`、`/home` 与 `/etc/sysupgrade.conf` 白名单路径，并清理旧 `upperdir` 的 `/usr`、`/lib`、`/var/lib/dpkg` 防止版本撕裂。如需恢复此前手动安装的软件包：
  ```sh
  sudo apt-restore-packages
  ```

### 4.2 一键原子回滚（`--rollback`）
若新固件异常但仍可进入系统，可直接原子切回上一版 `fit.old`（无需重新下载镜像）：
```sh
sudo fit-sysupgrade --rollback
sudo reboot
```
> `--rollback` 会先读取并校验 `fit.old` 头部合法的 `/images/rootfs` 节点，随后通过单次 `ubirename /dev/ubi0 fit fit.old fit.old fit` 原子互换 `fit` 与 `fit.old`（支持再次 `--rollback` 切回）。

### 4.3 存量满盘设备回收 `64 MiB` 预留空间 / 恢复出厂设置
若设备早先由旧版 U-Boot 或外部工具把 `rootfs_data` 占满 100% 空间导致 `fit-sysupgrade` 提示 `insufficient free PEBs`：
- **方式 A（命令行重置并重建预留空间）**：先备份 `/etc`，再执行 `sudo fit-sysupgrade -n <image.itb>`（或创建 `/run/overlay/.factory-reset` 后重启），`overlay-ubi` 启动时会自动释放并重建预留 `64 MiB` 空间的 `rootfs_data`；
- **方式 B（不丢配置）**：通过 `uboot-an758x` Web 恢复页（`http://192.168.0.1/`）直接刷写新版 `.itb`。

---

## 5. VoIP 电话口（SLIC）离线逆向探测

在宿主机上对已解包的原厂烽火固件目录或原厂 `.dtb` 运行探测脚本，可快速定位板载 SLIC 芯片型号、SPI 片选与复位 GPIO：

```sh
./tools/hw-probe/extract-voip-hw.sh /path/to/unpacked-stock-rootfs
./tools/hw-probe/extract-voip-hw.sh /path/to/stock.dtb
```

后续硬件定义确认流程参见 [05-voip-fxs-roadmap.md](05-voip-fxs-roadmap.md)。
