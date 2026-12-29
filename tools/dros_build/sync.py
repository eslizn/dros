"""Upstream fetching, lock inspection, openwrt sync, and Zero-Fuzz patch verification."""

from __future__ import annotations

import hashlib
import json
import re
import shutil
import subprocess
import tempfile
import urllib.request
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import yaml

from dros_build.loader import VALID_KERNEL_CHANNELS, load_upstreams, stream_patch_dir

PATCH_LAYERS = ("00-mainline-backports", "10-openwrt-bsp", "20-custom")
UPSTREAM_COMMIT_RE = re.compile(r"^X-Upstream-Commit:\s*([0-9a-fA-F]{7,40})\s*$", re.MULTILINE)
UPSTREAM_SOURCE_RE = re.compile(r"^X-Upstream-Source:\s*(\S+)\s*$", re.MULTILINE)
INTERNALIZED_PATCH_SOURCE = "dros/airoha-pon"
DIFF_HDR_RE = re.compile(r"^(?:diff --git |Index: |--- (?:a/|/dev/null))", re.MULTILINE)
FILE_HDR_RE = re.compile(r"^(?:---|\+\+\+) (?:a/|b/)?([^\t\r\n]+)", re.MULTILINE)
VERSION_RE = re.compile(r"^v?(\d+)\.(\d+)(?:\.(\d+))?(?:-rc(\d+))?$")

DEFAULT_RELEASES_FEED_URL = "https://www.kernel.org/releases.json"
CHANNEL_ALLOWED_MONIKERS: dict[str, frozenset[str]] = {
    "latest-lts": frozenset({"longterm"}),
    "pinned-lts": frozenset({"longterm"}),
    "stable": frozenset({"longterm", "stable"}),
    "mainline": frozenset({"longterm", "stable", "mainline"}),
}

LINUX_FIRMWARE_BASE_URL = (
    "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain"
)
LINUX_FIRMWARE_FILES = (
    "airoha/en7581_npu_data.bin",
    "airoha/en7581_npu_rv32.bin",
    "mediatek/mt7916_wa.bin",
    "mediatek/mt7916_wm.bin",
    "mediatek/mt7916_rom_patch.bin",
)

# Exact git repositories cloned into build/sources/<name>.
FETCH_GIT_UPSTREAMS = ("airoha-mt76",)

# Layer 00: exact generic prerequisite patches from openwrt/openwrt target/linux/generic.
# Strictly excludes 510-block-add-uImage.FIT-subimage-block-driver.patch (fitblk),
# 490..494 UBI auto-mount hacks, 400 mtdsplit, 497 mtdconcat, 430 mtk_bmt, and
# 600 fraglist-GRO hack.
LAYER_00_GENERIC_PATCHES: tuple[tuple[str, str], ...] = (
    # 01: bitfield helpers (__field_prep / field_prep / field_get)
    (
        "010-v6.19-bitfield-Add-less-checking-__FIELD_-GET-PREP.patch",
        "backport-6.18/211-01-v6.19-bitfield-Add-less-checking-__FIELD_-GET-PREP.patch",
    ),
    (
        "011-v6.19-bitfield-Add-non-constant-field_-prep-get-helpers.patch",
        "backport-6.18/211-02-v6.19-bitfield-Add-non-constant-field_-prep-get-helpers.patch",
    ),
    # 02: nvmem u-boot-env & mac-base fixed-layout & ascii-env (used by FiberHome DTS)
    (
        "020-v6.19-nvmem-layouts-u-boot-env-add-optional-env-size-property.patch",
        "backport-6.18/010-v6.19-nvmem-layouts-u-boot-env-add-optional-env-size-property.patch",
    ),
    (
        "021-v7.3-nvmem-layouts-u-boot-env-check-earlier-ethaddr.patch",
        "backport-6.18/050-v7.3-nvmem-layouts-u-boot-env-check-earlier-ethaddr.patch",
    ),
    (
        "022-nvmem-core-support-mac-base-fixed-layout-cells.patch",
        "pending-6.18/804-nvmem-core-support-mac-base-fixed-layout-cells.patch",
    ),
    (
        "023-01-nvmem-u-boot-env-post-process-ignore-quotes.patch",
        "pending-6.18/805-01-nvmem-u-boot-env-post-process-ignore-quotes.patch",
    ),
    (
        "023-02-nvmem-u-boot-env-post-process-more-macaddr-names.patch",
        "pending-6.18/805-02-nvmem-u-boot-env-post-process-more-macaddr-names.patch",
    ),
    (
        "023-03-nvmem-u-boot-env-post-process-ethaddr-numbered.patch",
        "pending-6.18/805-03-nvmem-u-boot-env-post-process-ethaddr-numbered.patch",
    ),
    (
        "023-04-nvmem-u-boot-env-post-process-radioaddr-numbered.patch",
        "pending-6.18/805-04-nvmem-u-boot-env-post-process-radioaddr-numbered.patch",
    ),
    (
        "024-01-nvmem-core-generalize-mac-base-cells-handling.patch",
        "pending-6.18/809-01-nvmem-core-generalize-mac-base-cells-handling.patch",
    ),
    (
        "024-02-nvmem-layouts-add-support-for-ascii-env-driver.patch",
        "pending-6.18/809-02-nvmem-layouts-add-support-for-ascii-env-driver.patch",
    ),
    (
        "024-03-nvmem-layouts-ascii-env-handle-CRLF-while-parsing.patch",
        "pending-6.18/809-03-nvmem-layouts-ascii-env-handle-CRLF-while-parsing.patch",
    ),
    # 03: MTD SPI-NAND prerequisites for airoha 130 & 488
    (
        "030-v6.19-mtd-spinand-esmt-add-support-for-F50L1G41LC.patch",
        "backport-6.18/434-v6.19-mtd-spinand-esmt-add-support-for-F50L1G41LC.patch",
    ),
    (
        "031-v7.3-mtd-spinand-add-support-for-HeYangTek-HYF1GQ4UDACAE.patch",
        "backport-6.18/436-v7.3-mtd-spinand-add-support-for-HeYangTek-HYF1GQ4UDACAE.patch",
    ),
    (
        "032-v7.5-mtd-spinand-foresee-add-support-for-FS35ND01G-S1Y2.patch",
        "backport-6.18/438-v7.5-mtd-spinand-foresee-add-support-for-FS35ND01G-S1Y2.patch",
    ),
    (
        "033-mtd-spinand-Add-support-for-Etron-EM73D044VCx.patch",
        "pending-6.18/487-mtd-spinand-Add-support-for-Etron-EM73D044VCx.patch",
    ),
    # 04: netdev_from_priv helper (used by airoha_eth patches)
    (
        "040-v7.1-net-add-netdev_from_priv-helper.patch",
        "backport-6.18/601-v7.1-net-add-netdev_from_priv-helper.patch",
    ),
    # 05: phylink, fwnode_pcs (CONFIG_FWNODE_PCS / linux/pcs/pcs-provider.h), MaxLinear GPY211
    (
        "050-v7.0-net-phylink-fix-NULL-pointer-deref-in-phylink_major_.patch",
        "backport-6.18/702-v7.0-net-phylink-fix-NULL-pointer-deref-in-phylink_major_.patch",
    ),
    (
        "051-01-v7.0-net-phylink-simplify-phylink_resolve-phylink_major_c.patch",
        "backport-6.18/703-01-v7.0-net-phylink-simplify-phylink_resolve-phylink_major_c.patch",
    ),
    (
        "051-02-v7.0-net-phylink-introduce-helpers-for-replaying-link-cal.patch",
        "backport-6.18/703-02-v7.0-net-phylink-introduce-helpers-for-replaying-link-cal.patch",
    ),
    (
        "052-v7.3-net-phylink-treat-PSGMII-as-an-inband-capable-interface.patch",
        "backport-6.18/704-v7.3-net-phylink-treat-PSGMII-as-an-inband-capable-interface.patch",
    ),
    (
        "053-v7.3-net-phylink-allow-PHYs-to-be-attached-in-802.3z-inba.patch",
        "backport-6.18/737-01-v7.3-net-phylink-allow-PHYs-to-be-attached-in-802.3z-inba.patch",
    ),
    (
        "054-net-phy-populate-host_interfaces-when-attaching-PHY.patch",
        "pending-6.18/706-net-phy-populate-host_interfaces-when-attaching-PHY.patch",
    ),
    (
        "055-01-net-phylink-keep-and-use-MAC-supported_interfaces-in.patch",
        "pending-6.18/737-01-net-phylink-keep-and-use-MAC-supported_interfaces-in.patch",
    ),
    (
        "055-02-net-phylink-introduce-internal-phylink-PCS-handling.patch",
        "pending-6.18/737-02-net-phylink-introduce-internal-phylink-PCS-handling.patch",
    ),
    (
        "055-03-net-pcs-implement-Firmware-node-support-for-PCS-driv.patch",
        "pending-6.18/737-03-net-pcs-implement-Firmware-node-support-for-PCS-driv.patch",
    ),
    (
        "055-04-net-phylink-save-phylink-instance-fwnode-on-phylink_.patch",
        "pending-6.18/737-04-net-phylink-save-phylink-instance-fwnode-on-phylink_.patch",
    ),
    (
        "055-07-net-phylink-add-.pcs_link_down-PCS-OP.patch",
        "pending-6.18/737-07-net-phylink-add-.pcs_link_down-PCS-OP.patch",
    ),
    (
        "055-08-dt-bindings-net-ethernet-controller-permit-to-define.patch",
        "pending-6.18/737-08-dt-bindings-net-ethernet-controller-permit-to-define.patch",
    ),
    (
        "056-01-v6.19-net-phy-mxl-gpy-add-support-for-MxL86211C.patch",
        "backport-6.18/730-10-v6.19-net-phy-mxl-gpy-add-support-for-MxL86211C.patch",
    ),
    (
        "056-02-v7.0-net-phy-mxl-gpy-implement-SGMII-in-band-configuratio.patch",
        "backport-6.18/730-11-v7.0-net-phy-mxl-gpy-implement-SGMII-in-band-configuratio.patch",
    ),
    (
        "056-03-v7.4-net-phy-mxl-gpy-add-2.5G-for-MXL86211C.patch",
        "backport-6.18/801-v7.4-net-phy-mxl-gpy-add-2.5G-for-MXL86211C.patch",
    ),
    # 06: dev_fill_forward_path & nft_flow_offload bridge fastpath & DEV_PATH_MTK_WDMA
    (
        "060-01-v7.3-net-pass-net_device_path_ctx-to-dev_fill_forward_path.patch",
        "backport-6.18/706-01-v7.3-net-pass-net_device_path_ctx-to-dev_fill_forward_path.patch",
    ),
    (
        "061-01-netfilter-utils-nf_ip-6-_checksum-_partial-correct-d.patch",
        "pending-6.18/675-01-netfilter-utils-nf_ip-6-_checksum-_partial-correct-d.patch",
    ),
    (
        "061-02-netfilter-bridge-Add-conntrack-double-vlan-and-pppoe.patch",
        "pending-6.18/675-02-netfilter-bridge-Add-conntrack-double-vlan-and-pppoe.patch",
    ),
    (
        "061-03-netfilter-nft_flow_offload-Add-DEV_PATH_MTK_WDMA-to-.patch",
        "pending-6.18/675-03-netfilter-nft_flow_offload-Add-DEV_PATH_MTK_WDMA-to-.patch",
    ),
    (
        "061-04-bridge-Introduce-DEV_PATH_BR_VLAN_KEEP_HW.patch",
        "pending-6.18/675-04-bridge-Introduce-DEV_PATH_BR_VLAN_KEEP_HW.patch",
    ),
    (
        "061-05-bridge-Add-filling-forward-path-from-port-to-port.patch",
        "pending-6.18/675-05-bridge-Add-filling-forward-path-from-port-to-port.patch",
    ),
    (
        "061-06-net-core-dev-Add-dev_fill_bridge_path.patch",
        "pending-6.18/675-06-net-core-dev-Add-dev_fill_bridge_path.patch",
    ),
    (
        "061-07-netfilter-nf_flow_table_offload-Add-nf_flow_rule_bri.patch",
        "pending-6.18/675-07-netfilter-nf_flow_table_offload-Add-nf_flow_rule_bri.patch",
    ),
    (
        "061-08-netfilter-nf_flow_table_inet-Add-nf_flowtable_type-f.patch",
        "pending-6.18/675-08-netfilter-nf_flow_table_inet-Add-nf_flowtable_type-f.patch",
    ),
    (
        "061-09-netfilter-nft_flow_offload-nft_flow_offload_eval-che.patch",
        "pending-6.18/675-09-netfilter-nft_flow_offload-nft_flow_offload_eval-che.patch",
    ),
    (
        "061-10-netfilter-nft_flow_offload-Add-NFPROTO_BRIDGE-to-val.patch",
        "pending-6.18/675-10-netfilter-nft_flow_offload-Add-NFPROTO_BRIDGE-to-val.patch",
    ),
    (
        "061-11-netfilter-nft_flow_offload-Add-bridgeflow-to-nft_flo.patch",
        "pending-6.18/675-11-netfilter-nft_flow_offload-Add-bridgeflow-to-nft_flo.patch",
    ),
    (
        "061-13-netfilter-nft_flow_offload-Set-hw_ifidx-in-nft_dev_f.patch",
        "pending-6.18/675-13-netfilter-nft_flow_offload-Set-hw_ifidx-in-nft_dev_f.patch",
    ),
    (
        "061-14-net-core-dev-Remove-WARN_ON-from-dev_fill_bridge_pat.patch",
        "pending-6.18/675-14-net-core-dev-Remove-WARN_ON-from-dev_fill_bridge_pat.patch",
    ),
    (
        "062-01-netfilter-nft_flow_offload-handle-netdevice-events-f.patch",
        "pending-6.18/700-netfilter-nft_flow_offload-handle-netdevice-events-f.patch",
    ),
    (
        "062-02-netfilter-nf_tables-ignore-EOPNOTSUPP-on-flowtable-d.patch",
        "pending-6.18/701-netfilter-nf_tables-ignore-EOPNOTSUPP-on-flowtable-d.patch",
    ),
    (
        "063-01-netfilter-flowtable-carry-a-priority-into-the-offload.patch",
        "pending-6.18/708-netfilter-flowtable-carry-a-priority-into-the-offload.patch",
    ),
    (
        "063-02-netfilter-flowtable-tear-down-direct-xmit-flows-when.patch",
        "pending-6.18/708-netfilter-flowtable-tear-down-direct-xmit-flows-when.patch",
    ),
    (
        "063-03-netfilter-flowtable-advertise-the-vlan-match-in-used_keys.patch",
        "pending-6.18/709-netfilter-flowtable-advertise-the-vlan-match-in-used_keys.patch",
    ),
    # 07: MTK WED & cfg80211 flow key (prereqs for 990-01 & airoha-mt76)
    (
        "070-v7.5-net-ethernet-mtk_wed-fix-double-free-with-mtk_wed_fr.patch",
        "backport-6.18/738-v7.5-net-ethernet-mtk_wed-fix-double-free-with-mtk_wed_fr.patch",
    ),
    (
        "071-00-net-ethernet-mtk_eth_soc-compile-out-netsys-v2-code-.patch",
        "pending-6.18/732-00-net-ethernet-mtk_eth_soc-compile-out-netsys-v2-code-.patch",
    ),
    (
        "071-01-net-ethernet-mtk_eth_soc-work-around-issue-with-send.patch",
        "pending-6.18/732-01-net-ethernet-mtk_eth_soc-work-around-issue-with-send.patch",
    ),
    (
        "071-03-net-ethernet-mtk_eth_soc-optimize-dma-ring-address-i.patch",
        "pending-6.18/732-03-net-ethernet-mtk_eth_soc-optimize-dma-ring-address-i.patch",
    ),
    (
        "071-04-net-ethernet-mtk_eth_soc-shrink-struct-mtk_tx_buf.patch",
        "pending-6.18/732-04-net-ethernet-mtk_eth_soc-shrink-struct-mtk_tx_buf.patch",
    ),
    (
        "071-05-net-ethernet-mtk_eth_soc-add-support-for-sending-fra.patch",
        "pending-6.18/732-05-net-ethernet-mtk_eth_soc-add-support-for-sending-fra.patch",
    ),
    (
        "072-net-ethernet-mediatek-enlarge-DMA-reserve-buffer.patch",
        "pending-6.18/734-net-ethernet-mediatek-enlarge-DMA-reserve-buffer.patch",
    ),
    (
        "073-03-net-ethernet-mtk_eth_soc-improve-keeping-track-of-of.patch",
        "pending-6.18/736-03-net-ethernet-mtk_eth_soc-improve-keeping-track-of-of.patch",
    ),
    (
        "073-04-net-ethernet-mediatek-fix-ppe-flow-accounting-for-L2.patch",
        "pending-6.18/736-04-net-ethernet-mediatek-fix-ppe-flow-accounting-for-L2.patch",
    ),
    (
        "073-05-net-ethernet-mtk_eth_soc-zero-initialize-PPE-flow-ta.patch",
        "pending-6.18/736-05-net-ethernet-mtk_eth_soc-zero-initialize-PPE-flow-ta.patch",
    ),
    (
        "074-09-net-ethernet-mtk_eth_soc-improve-probe-deferal.patch",
        "pending-6.18/737-09-net-ethernet-mtk_eth_soc-improve-probe-deferal.patch",
    ),
    (
        "074-10-net-ethernet-mtk_eth_soc-add-paths-and-SerDes-modes-.patch",
        "pending-6.18/737-10-net-ethernet-mtk_eth_soc-add-paths-and-SerDes-modes-.patch",
    ),
    (
        "075-net-ethernet-mtk_wed-bypass-the-RROQM-when-hw_rro-is.patch",
        "pending-6.18/794-net-ethernet-mtk_wed-bypass-the-RROQM-when-hw_rro-is.patch",
    ),
    (
        "076-01-net-ethernet-mtk_ppe_offload-use-rhashtable_lookup_f.patch",
        "pending-6.18/795-01-net-ethernet-mtk_ppe_offload-use-rhashtable_lookup_f.patch",
    ),
    (
        "076-02-net-ethernet-mtk_ppe-set-tport_idx-on-netsys_v3-for-.patch",
        "pending-6.18/795-02-net-ethernet-mtk_ppe-set-tport_idx-on-netsys_v3-for-.patch",
    ),
    (
        "076-03-net-ethernet-mtk_ppe_offload-set-output-device-befor.patch",
        "pending-6.18/795-03-net-ethernet-mtk_ppe_offload-set-output-device-befor.patch",
    ),
    (
        "076-04-net-ethernet-mtk_eth_soc-per-SoC-QDMA-TX-queue-count.patch",
        "pending-6.18/795-04-net-ethernet-mtk_eth_soc-per-SoC-QDMA-TX-queue-count.patch",
    ),
    (
        "076-05-net-ethernet-mtk_eth_soc-add-per-conduit-DSA-user-po.patch",
        "pending-6.18/795-05-net-ethernet-mtk_eth_soc-add-per-conduit-DSA-user-po.patch",
    ),
    (
        "076-06-net-ethernet-mtk_eth_soc-use-DSA-queue-map-in-TX-pat.patch",
        "pending-6.18/795-06-net-ethernet-mtk_eth_soc-use-DSA-queue-map-in-TX-pat.patch",
    ),
    (
        "076-07-net-ethernet-mtk_ppe_offload-use-DSA-queue-map-in-fl.patch",
        "pending-6.18/795-07-net-ethernet-mtk_ppe_offload-use-DSA-queue-map-in-fl.patch",
    ),
    (
        "076-09-net-ethernet-mtk_ppe-offload-flows-to-MxL862xx-switc.patch",
        "pending-6.18/795-09-net-ethernet-mtk_ppe-offload-flows-to-MxL862xx-switc.patch",
    ),
    (
        "077-00-wifi-cfg80211-add-the-flow-key-and-flow-description-.patch",
        "pending-6.18/797-00-wifi-cfg80211-add-the-flow-key-and-flow-description-.patch",
    ),
    (
        "077-01-net-ethernet-mtk_eth_soc-query-the-wireless-driver-f.patch",
        "pending-6.18/797-01-net-ethernet-mtk_eth_soc-query-the-wireless-driver-f.patch",
    ),
    (
        "077-02-net-ethernet-mtk_eth_soc-report-the-last-use-of-offl.patch",
        "pending-6.18/797-02-net-ethernet-mtk_eth_soc-report-the-last-use-of-offl.patch",
    ),
    (
        "078-01-net-ethernet-mtk_wed-attach-a-PCIe-device-of-domain-.patch",
        "pending-6.18/799-net-ethernet-mtk_wed-attach-a-PCIe-device-of-domain-.patch",
    ),
    (
        "078-02-net-ethernet-mtk_wed-free-the-rx-buffers-when-the-wo.patch",
        "pending-6.18/799-02-net-ethernet-mtk_wed-free-the-rx-buffers-when-the-wo.patch",
    ),
    (
        "078-03-net-ethernet-mtk_wed-handle-a-failed-init_rx_buf.patch",
        "pending-6.18/799-03-net-ethernet-mtk_wed-handle-a-failed-init_rx_buf.patch",
    ),
    # 08: PHY Makefile prereq for airoha 263-02
    (
        "080-v7.0-phy-enter-drivers-phy-Makefile-even-without-CONFIG_G.patch",
        "backport-6.18/785-v7.0-11-phy-enter-drivers-phy-Makefile-even-without-CONFIG_G.patch",
    ),
)

# Excluded from openwrt/openwrt target/linux/airoha/patches-6.18:
# - 743, 762: Realtek RTL8261/RTL8221B PHY patches (require unrelated Realtek generic patches).
# - 900, 901: OpenWrt-only mtk_bmt hack (hack-6.18/430-mtk-bmt-support.patch); FiberHome has no BMT.
# - 980: Reverts OpenWrt's hack-6.18/600-net-enable-fraglist-GRO-by-default.patch (not applied).
SKIP_OPENWRT_AIROHA_PATCHES: frozenset[str] = frozenset(
    {
        "743-net-phy-realtek-add-RTL8261-USXGMII-inband-control.patch",
        "762-net-phy-realtek-rtl8221b-led-init.patch",
        "900-airoha-bmt-support.patch",
        "901-snand-mtk-bmt-support.patch",
        "980-revert-fraglist-gro-by-default.patch",
    }
)


@dataclass(frozen=True)
class PatchLayerStatus:
    layer: str
    patch_count: int
    provenance_count: int
    patches: list[str]


def _run(
    cmd: list[str],
    *,
    check: bool = True,
    input_text: str | None = None,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, check=check, text=True, capture_output=True, input=input_text)


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _download_file(url: str, dest: Path, expected_sha256: str | None = None) -> Path:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.is_file():
        if expected_sha256 is None or _sha256_file(dest) == expected_sha256:
            return dest
        dest.unlink()
    tmp_path = dest.with_suffix(dest.suffix + ".part")
    with urllib.request.urlopen(url, timeout=120) as resp, tmp_path.open("wb") as fh:
        shutil.copyfileobj(resp, fh)
    if expected_sha256 is not None:
        actual = _sha256_file(tmp_path)
        if actual != expected_sha256:
            tmp_path.unlink(missing_ok=True)
            raise ValueError(f"SHA256 mismatch for {url}: expected {expected_sha256}, got {actual}")
    tmp_path.replace(dest)
    return dest


def _clone_pinned_git(name: str, url: str, commit: str, dest: Path) -> Path:
    if (dest / ".git").is_dir():
        head = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=False).stdout.strip()
        if head == commit:
            return dest
        shutil.rmtree(dest)
    dest.mkdir(parents=True, exist_ok=True)
    _run(["git", "-C", str(dest), "init", "-q"])
    _run(["git", "-C", str(dest), "remote", "add", "origin", url])
    shallow = _run(["git", "-C", str(dest), "fetch", "--depth", "1", "origin", commit], check=False)
    if shallow.returncode != 0:
        shutil.rmtree(dest)
        _run(["git", "clone", url, str(dest)])
    _run(["git", "-C", str(dest), "checkout", "-q", "--detach", commit])
    actual = _run(["git", "-C", str(dest), "rev-parse", "HEAD"]).stdout.strip()
    if actual != commit:
        raise ValueError(f"{name} checked out {actual}, expected {commit}")
    return dest


def fetch_upstreams(
    repo_root: Path,
    *,
    cache_dir: Path | None = None,
    include_firmware: bool = True,
) -> dict[str, Path]:
    """Download and cache all locked upstream tarballs, pinned git repos, and firmware blobs."""
    lock = load_upstreams(repo_root)
    upstreams = lock.get("upstreams", {})
    sources_dir = cache_dir if cache_dir is not None else (repo_root / "build" / "sources")
    sources_dir.mkdir(parents=True, exist_ok=True)
    fetched: dict[str, Path] = {}

    for name, info in upstreams.items():
        if not isinstance(info, dict) or info.get("role") != "kernel-base":
            continue
        if not info.get("enabled", True):
            continue
        version = info.get("version")
        tarball_url = info.get("tarball_url")
        sha256 = info.get("sha256")
        if version and tarball_url:
            tarball = sources_dir / f"linux-{version}.tar.xz"
            expected_sha = str(sha256) if sha256 else None
            fetched[name] = _download_file(str(tarball_url), tarball, expected_sha)

    for name in FETCH_GIT_UPSTREAMS:
        info = upstreams.get(name)
        if not info or not info.get("enabled", True):
            continue
        commit = info.get("commit")
        url = info.get("url")
        if not commit or not url:
            raise ValueError(
                f"Upstream {name!r} missing url or pinned commit in upstreams.lock.yaml"
            )
        fetched[name] = _clone_pinned_git(name, str(url), str(commit), sources_dir / name)

    if include_firmware:
        fw_dir = sources_dir / "linux-firmware"
        fw_info = upstreams.get("linux-firmware")
        if isinstance(fw_info, dict):
            if fw_info.get("enabled", True):
                base_url = str(fw_info.get("plain_base_url") or LINUX_FIRMWARE_BASE_URL).rstrip("/")
                commit = fw_info.get("commit")
                query = f"?id={commit}" if commit else ""
                files_map = fw_info.get("files")
                if isinstance(files_map, dict) and files_map:
                    for rel, sha256 in files_map.items():
                        _download_file(
                            f"{base_url}/{rel}{query}",
                            fw_dir / str(rel),
                            str(sha256) if sha256 else None,
                        )
                else:
                    for rel in LINUX_FIRMWARE_FILES:
                        _download_file(f"{base_url}/{rel}{query}", fw_dir / rel)
                fetched["linux-firmware"] = fw_dir
        else:
            for rel in LINUX_FIRMWARE_FILES:
                _download_file(f"{LINUX_FIRMWARE_BASE_URL}/{rel}", fw_dir / rel)
            fetched["linux-firmware"] = fw_dir

    return fetched


def _split_patch_header(raw_patch: str) -> list[str]:
    hdr_lines: list[str] = []
    for line in raw_patch.splitlines():
        if line.startswith(("diff --git ", "Index: ", "--- a/", "--- /dev/null")):
            break
        if line.strip() == "---":
            break
        hdr_lines.append(line)
    return hdr_lines


def _extract_header(
    raw_patch: str,
    commit: str,
    upstream_path: str,
    *,
    source: str = "openwrt/openwrt",
) -> str:
    hdr_lines = [
        ln
        for ln in _split_patch_header(raw_patch)
        if not ln.startswith(("X-Upstream-Source:", "X-Upstream-Commit:", "X-Upstream-Path:"))
    ]
    prov = [f"X-Upstream-Source: {source}"]
    if commit:
        prov.append(f"X-Upstream-Commit: {commit}")
    if upstream_path:
        prov.append(f"X-Upstream-Path: {upstream_path}")
    if not hdr_lines:
        return "\n".join(prov) + "\n\n---\n"
    insert_at = len(hdr_lines)
    for idx, ln in enumerate(hdr_lines):
        if ln == "":
            insert_at = idx
            break
    merged = hdr_lines[:insert_at] + prov + hdr_lines[insert_at:]
    return "\n".join(merged).rstrip("\n") + "\n\n---\n"


def _touched_paths(raw_patch: str) -> list[str]:
    paths: list[str] = []
    seen: set[str] = set()
    for match in FILE_HDR_RE.finditer(raw_patch):
        rel = match.group(1).strip()
        if rel == "/dev/null":
            continue
        if rel.startswith(("a/", "b/")):
            rel = rel[2:]
        if rel not in seen:
            seen.add(rel)
            paths.append(rel)
    return paths


def _diff_snapshots(tree: Path, snapshots: dict[str, bytes | None]) -> str:
    chunks: list[str] = []
    for rel in sorted(snapshots):
        old_bytes = snapshots[rel]
        target = tree / rel
        new_bytes = target.read_bytes() if target.is_file() else None
        if old_bytes == new_bytes:
            continue
        with tempfile.TemporaryDirectory() as td:
            old_file = Path(td) / "old"
            new_file = Path(td) / "new"
            if old_bytes is not None:
                old_file.write_bytes(old_bytes)
            if new_bytes is not None:
                new_file.write_bytes(new_bytes)
            a_arg = str(old_file) if old_bytes is not None else "/dev/null"
            b_arg = str(new_file) if new_bytes is not None else "/dev/null"
            res = _run(
                ["git", "diff", "--no-index", "--no-color", "-U3", a_arg, b_arg],
                check=False,
            )
            if res.returncode not in (0, 1):
                raise RuntimeError(f"git diff --no-index failed for {rel}: {res.stderr.strip()}")
            if not res.stdout.strip():
                continue
            fixed: list[str] = []
            for ln in res.stdout.splitlines():
                if ln.startswith("diff --git "):
                    fixed.append(f"diff --git a/{rel} b/{rel}")
                elif ln.startswith("--- "):
                    fixed.append("--- /dev/null" if old_bytes is None else f"--- a/{rel}")
                elif ln.startswith("+++ "):
                    fixed.append("+++ /dev/null" if new_bytes is None else f"+++ b/{rel}")
                elif ln.startswith("index "):
                    continue
                else:
                    fixed.append(ln)
            chunks.append("\n".join(fixed) + "\n")
    return "".join(chunks)


def _apply_and_refresh(
    tree: Path,
    src_path: Path,
    dst_path: Path,
    commit: str,
    upstream_rel: str,
    *,
    source: str = "openwrt/openwrt",
) -> str:
    raw = src_path.read_text(encoding="utf-8", errors="replace")
    header = _extract_header(raw, commit, upstream_rel, source=source)
    paths = _touched_paths(raw)
    snapshots = {
        rel: (tree / rel).read_bytes() if (tree / rel).is_file() else None for rel in paths
    }

    pcheck = _run(
        ["patch", "-d", str(tree), "-p1", "--dry-run", "--fuzz=0", "--batch", "--forward"],
        check=False,
        input_text=raw,
    )
    gcheck = _run(
        ["git", "-C", str(tree), "apply", "--check", "--whitespace=nowarn", str(src_path)],
        check=False,
    )
    combined = f"{pcheck.stdout}\n{pcheck.stderr}"
    needs_refresh = (
        gcheck.returncode != 0
        or pcheck.returncode != 0
        or "offset" in combined
        or "fuzz" in combined
    )
    if not needs_refresh:
        _run(["git", "-C", str(tree), "apply", "--whitespace=nowarn", str(src_path)])
        match = DIFF_HDR_RE.search(raw)
        body = raw[match.start() :] if match else raw
        dst_path.write_text(header + body.lstrip("\n"), encoding="utf-8")
        return "exact"

    rev_check = _run(
        [
            "git",
            "-C",
            str(tree),
            "apply",
            "--reverse",
            "--check",
            "--whitespace=nowarn",
            str(src_path),
        ],
        check=False,
    )
    if rev_check.returncode == 0:
        return "already_applied"

    gapply = _run(
        ["git", "-C", str(tree), "apply", "--whitespace=nowarn", str(src_path)],
        check=False,
    )
    mode = "refreshed_offset"
    if gapply.returncode != 0:
        papply = _run(
            ["patch", "-d", str(tree), "-p1", "--fuzz=2", "--batch", "--forward"],
            check=False,
            input_text=raw,
        )
        if papply.returncode != 0:
            for rel, old_bytes in snapshots.items():
                fp = tree / rel
                if old_bytes is None:
                    fp.unlink(missing_ok=True)
                else:
                    fp.parent.mkdir(parents=True, exist_ok=True)
                    fp.write_bytes(old_bytes)
                (tree / f"{rel}.orig").unlink(missing_ok=True)
                (tree / f"{rel}.rej").unlink(missing_ok=True)
            raise RuntimeError(
                f"Failed to apply {upstream_rel}: {gapply.stderr.strip()} | {papply.stdout.strip()}"
            )
        mode = "refreshed_fuzz"
        for rel in paths:
            (tree / f"{rel}.orig").unlink(missing_ok=True)
            rej = tree / f"{rel}.rej"
            if rej.exists():
                rej.unlink(missing_ok=True)
                raise RuntimeError(f"Patch reject generated for {upstream_rel}: {rel}")

    diff_body = _diff_snapshots(tree, snapshots)
    if not diff_body.strip():
        return "empty"
    dst_path.write_text(header + diff_body, encoding="utf-8")
    return mode


def _read_internalized_dts(dts_dir: Path) -> set[str]:
    manifest = dts_dir / "internalized-dts.txt"
    if not manifest.is_file():
        return set()
    entries: set[str] = set()
    for raw_line in manifest.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        entries.add(line)
    return entries


def parse_upstream_source(patch_path: Path) -> str | None:
    text = patch_path.read_text(encoding="utf-8", errors="replace")
    header = "\n".join(_split_patch_header(text))
    match = UPSTREAM_SOURCE_RE.search(header)
    return match.group(1) if match else None


def _is_internalized_patch(patch_path: Path) -> bool:
    return parse_upstream_source(patch_path) == INTERNALIZED_PATCH_SOURCE


def _apply_internalized_patch(tree: Path, src_path: Path, dst_path: Path) -> str:
    raw = src_path.read_text(encoding="utf-8", errors="replace")
    pcheck = _run(
        ["patch", "-d", str(tree), "-p1", "--dry-run", "--fuzz=0", "--batch", "--forward"],
        check=False,
        input_text=raw,
    )
    gcheck = _run(
        ["git", "-C", str(tree), "apply", "--check", "--whitespace=nowarn", str(src_path)],
        check=False,
    )
    combined = f"{pcheck.stdout}\n{pcheck.stderr}"
    if (
        gcheck.returncode == 0
        and pcheck.returncode == 0
        and "offset" not in combined
        and "fuzz" not in combined
    ):
        _run(["git", "-C", str(tree), "apply", "--whitespace=nowarn", str(src_path)])
        shutil.copy2(src_path, dst_path)
        return "preserved_exact"
    return _apply_and_refresh(
        tree, src_path, dst_path, "", "", source=INTERNALIZED_PATCH_SOURCE
    )


def sync_openwrt_patches_and_dts(
    repo_root: Path,
    *,
    openwrt_dir: Path | None = None,
    kernel_stream: str = "6.18",
    verify_tree: Path | None = None,
) -> dict[str, Any]:
    """Sync non-internalized AN7581 DTS and merge official openwrt/openwrt patches.

    Preserves every DTS listed in ``targets/airoha/an7581/dts/internalized-dts.txt``
    and every ``.patch`` carrying ``X-Upstream-Source: dros/airoha-pon`` in layers
    ``00-mainline-backports`` and ``10-openwrt-bsp``.
    """
    lock = load_upstreams(repo_root)
    openwrt_info = lock["upstreams"]["openwrt"]
    openwrt_commit = str(openwrt_info["commit"])
    src_root = openwrt_dir if openwrt_dir is not None else (repo_root / "build/sources/openwrt")
    if openwrt_dir is None:
        _clone_pinned_git("openwrt", str(openwrt_info["url"]), openwrt_commit, src_root)
    target = repo_root / "targets/airoha/an7581"
    patches = stream_patch_dir(repo_root, "airoha/an7581", kernel_stream)
    if not (src_root / "target/linux/airoha/dts").is_dir():
        raise FileNotFoundError("Missing openwrt/openwrt DTS directory")
    with tempfile.TemporaryDirectory(dir=target) as tmp:
        stage = Path(tmp)
        shutil.copytree(target / "dts", stage / "dts")
        if patches.exists():
            shutil.copytree(patches, stage / "queue")
        result = _stage_openwrt(
            src_root, openwrt_commit, kernel_stream, verify_tree, stage / "dts", stage / "queue"
        )
        if not result["dts_count"] and not result["preserved_dts_files"]:
            raise ValueError("Empty openwrt/openwrt DTS set")
        updates = [(stage / "dts", target / "dts")]
        if verify_tree is not None:
            verify_patch_queue_clean(verify_tree, stage / "queue")
            updates.append((stage / "queue", patches))
        moved = []
        try:
            for new, live in updates:
                backup = stage / (new.name + ".old")
                if live.exists():
                    live.rename(backup)
                moved.append((live, backup))
                new.rename(live)
        except BaseException:
            for live, backup in reversed(moved):
                if live.exists():
                    shutil.rmtree(live)
                if backup.exists():
                    backup.rename(live)
            raise
        return result


def _stage_openwrt(
    src_root: Path,
    openwrt_commit: str,
    kernel_stream: str,
    verify_tree: Path | None,
    dts_dst: Path,
    patch_out: Path,
) -> dict[str, Any]:
    dts_src = src_root / "target/linux/airoha/dts"
    dts_dst.mkdir(parents=True, exist_ok=True)
    internalized_dts = _read_internalized_dts(dts_dst)

    synced_dts: list[str] = []
    preserved_dts_set: set[str] = set()
    for pattern in ("an7581*.dts", "an7581*.dtsi", "an758x*.dtsi"):
        for src in sorted(dts_src.glob(pattern)):
            if src.name in internalized_dts:
                preserved_dts_set.add(src.name)
                continue
            shutil.copy2(src, dts_dst / src.name)
            synced_dts.append(src.name)
    for name in sorted(internalized_dts):
        if (dts_dst / name).is_file():
            preserved_dts_set.add(name)
    preserved_dts = sorted(preserved_dts_set)

    gen_dir = src_root / "target/linux/generic"
    airoha_dir = src_root / f"target/linux/airoha/patches-{kernel_stream}"

    if verify_tree is None:
        return {
            "openwrt_commit": openwrt_commit,
            "dts_count": len(synced_dts),
            "dts_files": synced_dts,
            "preserved_dts_files": preserved_dts,
            "patches_synced": False,
        }

    if not any(airoha_dir.glob("*.patch")):
        raise ValueError("Missing openwrt/openwrt patch set")

    stats: dict[str, int] = {}
    preserved_patches: dict[str, list[str]] = {}
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        wt_path = td_path / "wt"
        preserved_store = td_path / "preserved"
        preserved_map: dict[str, dict[str, Path]] = {}

        for layer in PATCH_LAYERS[:2]:
            ldir = patch_out / layer
            ldir.mkdir(parents=True, exist_ok=True)
            layer_keep: dict[str, Path] = {}
            keep_dir = preserved_store / layer
            keep_dir.mkdir(parents=True, exist_ok=True)
            for existing in sorted(ldir.glob("*.patch")):
                if _is_internalized_patch(existing):
                    saved = keep_dir / existing.name
                    shutil.copy2(existing, saved)
                    layer_keep[existing.name] = saved
                existing.unlink()
            preserved_map[layer] = layer_keep
            preserved_patches[layer] = sorted(layer_keep.keys())

        base_ref = (
            _run(["git", "-C", str(verify_tree), "rev-list", "--max-parents=0", "HEAD"])
            .stdout.strip()
            .splitlines()[0]
        )
        _run(["git", "-C", str(verify_tree), "worktree", "add", "--detach", str(wt_path), base_ref])
        try:
            # Merge official openwrt/openwrt generic patches with preserved internalized patches.
            candidates_00: dict[str, tuple[str, Path, str]] = {}
            for out_name, rel in LAYER_00_GENERIC_PATCHES:
                if out_name in preserved_map["00-mainline-backports"]:
                    continue
                candidates_00[out_name] = (
                    "openwrt",
                    gen_dir / rel,
                    f"target/linux/generic/{rel}",
                )
            for name, saved_path in preserved_map["00-mainline-backports"].items():
                candidates_00[name] = ("internalized", saved_path, "")

            for out_name in sorted(candidates_00):
                kind, src_path, upstream_rel = candidates_00[out_name]
                dst_path = patch_out / "00-mainline-backports" / out_name
                if kind == "internalized":
                    res = _apply_internalized_patch(wt_path, src_path, dst_path)
                else:
                    res = _apply_and_refresh(
                        wt_path,
                        src_path,
                        dst_path,
                        openwrt_commit,
                        upstream_rel,
                        source="openwrt/openwrt",
                    )
                stats[res] = stats.get(res, 0) + 1

            # Merge official openwrt/openwrt airoha patches with preserved internalized patches
            # in strict sorted filename order so interleaved sequences (e.g. 607 -> 608 -> 609)
            # apply accurately.
            candidates_10: dict[str, tuple[str, Path, str]] = {}
            for src in sorted(airoha_dir.glob("*.patch")):
                if src.name in SKIP_OPENWRT_AIROHA_PATCHES:
                    continue
                if src.name in preserved_map["10-openwrt-bsp"]:
                    continue
                candidates_10[src.name] = (
                    "openwrt",
                    src,
                    f"target/linux/airoha/patches-{kernel_stream}/{src.name}",
                )
            for name, saved_path in preserved_map["10-openwrt-bsp"].items():
                candidates_10[name] = ("internalized", saved_path, "")

            for out_name in sorted(candidates_10):
                kind, src_path, upstream_rel = candidates_10[out_name]
                dst_path = patch_out / "10-openwrt-bsp" / out_name
                if kind == "internalized":
                    res = _apply_internalized_patch(wt_path, src_path, dst_path)
                else:
                    res = _apply_and_refresh(
                        wt_path,
                        src_path,
                        dst_path,
                        openwrt_commit,
                        upstream_rel,
                        source="openwrt/openwrt",
                    )
                stats[res] = stats.get(res, 0) + 1

            # 20-custom is maintained locally and verified together with the new queue.
        finally:
            _run(
                ["git", "-C", str(verify_tree), "worktree", "remove", "--force", str(wt_path)],
                check=False,
            )

    return {
        "openwrt_commit": openwrt_commit,
        "dts_count": len(synced_dts),
        "dts_files": synced_dts,
        "preserved_dts_files": preserved_dts,
        "preserved_patches": preserved_patches,
        "patches_synced": True,
        "stats": stats,
        "layers": [
            {
                "layer": s.layer,
                "patch_count": s.patch_count,
                "provenance_count": s.provenance_count,
            }
            for s in scan_patch_queue(patch_out)
        ],
    }


def verify_patch_queue_clean(
    kernel_tree: Path,
    target_patch_dir: Path,
    *,
    base_ref: str | None = None,
) -> list[dict[str, str]]:
    """Verify every patch in 00 -> 10 -> 20 applies cleanly with zero fuzz and zero offset."""
    if not (kernel_tree / ".git").is_dir():
        raise ValueError(f"Expected a git-initialized kernel tree at {kernel_tree}")

    resolved_ref = base_ref
    if resolved_ref is None:
        resolved_ref = (
            _run(["git", "-C", str(kernel_tree), "rev-list", "--max-parents=0", "HEAD"])
            .stdout.strip()
            .splitlines()[0]
        )

    results: list[dict[str, str]] = []
    with tempfile.TemporaryDirectory() as td:
        wt_path = Path(td) / "wt"
        _run(
            [
                "git",
                "-C",
                str(kernel_tree),
                "worktree",
                "add",
                "--detach",
                str(wt_path),
                resolved_ref,
            ]
        )
        try:
            for layer in PATCH_LAYERS:
                layer_dir = target_patch_dir / layer
                if not layer_dir.is_dir():
                    continue
                for patch_path in sorted(layer_dir.glob("*.patch")):
                    raw = patch_path.read_text(encoding="utf-8", errors="replace")
                    gcheck = _run(
                        [
                            "git",
                            "-C",
                            str(wt_path),
                            "apply",
                            "--check",
                            "--whitespace=nowarn",
                            str(patch_path),
                        ],
                        check=False,
                    )
                    if gcheck.returncode != 0:
                        raise RuntimeError(
                            f"git apply --check failed for {layer}/{patch_path.name}: "
                            f"{gcheck.stderr.strip()}"
                        )
                    pcheck = _run(
                        [
                            "patch",
                            "-d",
                            str(wt_path),
                            "-p1",
                            "--dry-run",
                            "--fuzz=0",
                            "--batch",
                            "--forward",
                        ],
                        check=False,
                        input_text=raw,
                    )
                    combined = f"{pcheck.stdout}\n{pcheck.stderr}"
                    if pcheck.returncode != 0 or "offset" in combined or "fuzz" in combined:
                        raise RuntimeError(
                            f"Zero-fuzz/zero-offset check failed for {layer}/{patch_path.name}: "
                            f"{combined.strip()}"
                        )
                    _run(
                        [
                            "git",
                            "-C",
                            str(wt_path),
                            "apply",
                            "--whitespace=nowarn",
                            str(patch_path),
                        ]
                    )
                    results.append({"layer": layer, "patch": patch_path.name, "status": "ok"})
        finally:
            _run(
                ["git", "-C", str(kernel_tree), "worktree", "remove", "--force", str(wt_path)],
                check=False,
            )
    if not results:
        raise ValueError(f"Empty patch queue: {target_patch_dir}")
    return results


def parse_upstream_commit(patch_path: Path) -> str | None:
    text = patch_path.read_text(encoding="utf-8", errors="replace")
    match = UPSTREAM_COMMIT_RE.search(text[:4096])
    return match.group(1) if match else None


def scan_patch_queue(target_patch_dir: Path) -> list[PatchLayerStatus]:
    results: list[PatchLayerStatus] = []
    for layer in PATCH_LAYERS:
        layer_dir = target_patch_dir / layer
        if not layer_dir.is_dir():
            results.append(
                PatchLayerStatus(layer=layer, patch_count=0, provenance_count=0, patches=[])
            )
            continue
        patches = sorted(p.name for p in layer_dir.glob("*.patch"))
        provenance = sum(
            1
            for name in patches
            if parse_upstream_commit(layer_dir / name) is not None
            or parse_upstream_source(layer_dir / name) == INTERNALIZED_PATCH_SOURCE
        )
        results.append(
            PatchLayerStatus(
                layer=layer,
                patch_count=len(patches),
                provenance_count=provenance,
                patches=patches,
            )
        )
    return results


def _parse_version_tuple(version: str) -> tuple[int, int, int, int]:
    match = VERSION_RE.match(version.strip())
    if match is None:
        raise ValueError(f"Unrecognized Linux kernel version string: {version!r}")
    major = int(match.group(1))
    minor = int(match.group(2))
    patch = int(match.group(3) or 0)
    rc = int(match.group(4)) if match.group(4) is not None else 999
    return (major, minor, patch, rc)


def _series_of(version: str) -> str:
    major, minor, _, _ = _parse_version_tuple(version)
    return f"{major}.{minor}"


def _default_tarball_url(version: str) -> str:
    major = _parse_version_tuple(version)[0]
    return f"https://cdn.kernel.org/pub/linux/kernel/v{major}.x/linux-{version}.tar.xz"


def select_target_kernel_release(
    releases_payload: dict[str, Any],
    *,
    channel: str = "latest-lts",
    target_stream: str | None = None,
    target_version: str | None = None,
    min_series: str | None = "6.18",
) -> dict[str, Any]:
    """Select the target Linux release from kernel.org releases.json under policy."""
    if channel not in VALID_KERNEL_CHANNELS:
        raise ValueError(
            f"Unsupported kernel_channel {channel!r}; expected one of {VALID_KERNEL_CHANNELS}"
        )
    raw_releases = releases_payload.get("releases")
    if not isinstance(raw_releases, list):
        raise ValueError("Invalid kernel.org releases payload: 'releases' list missing")

    parsed_entries: list[tuple[tuple[int, int, int, int], dict[str, Any]]] = []
    for entry in raw_releases:
        if not isinstance(entry, dict) or bool(entry.get("eol")):
            continue
        ver = str(entry.get("version") or "").strip()
        if not VERSION_RE.match(ver):
            continue
        parsed_entries.append((_parse_version_tuple(ver), entry))

    if channel == "pinned":
        if not target_version:
            raise ValueError("target_version is required when channel='pinned'")
        pinned_tuple = _parse_version_tuple(target_version)
        matched = next(
            (e for vt, e in parsed_entries if vt == pinned_tuple),
            None,
        )
        selected_ver = str(matched["version"]) if matched else target_version
        selected_moniker = str(matched.get("moniker", "pinned")) if matched else "pinned"
        selected_source = (
            str(matched.get("source")) if matched and matched.get("source")
            else _default_tarball_url(selected_ver)
        )
        released_obj = matched.get("released") if matched else None
        released_date = (
            released_obj.get("isodate") if isinstance(released_obj, dict) else released_obj
        )
        ignored = sorted(
            (
                {"version": str(e["version"]), "moniker": str(e.get("moniker", ""))}
                for vt, e in parsed_entries
                if vt > pinned_tuple
            ),
            key=lambda item: _parse_version_tuple(item["version"]),
            reverse=True,
        )
        return {
            "channel": channel,
            "version": selected_ver,
            "series": _series_of(selected_ver),
            "moniker": selected_moniker,
            "source": selected_source,
            "released": released_date,
            "ignored_newer_non_lts": ignored,
        }

    if channel == "pinned-lts" and not target_stream:
        raise ValueError("target_stream is required when channel='pinned-lts'")

    allowed = CHANNEL_ALLOWED_MONIKERS[channel]
    min_tuple = _parse_version_tuple(min_series)[:2] if min_series else None
    candidates: list[tuple[tuple[int, int, int, int], dict[str, Any]]] = []
    for vt, entry in parsed_entries:
        moniker = str(entry.get("moniker") or "")
        if moniker not in allowed:
            continue
        series = f"{vt[0]}.{vt[1]}"
        if target_stream is not None:
            if series != target_stream:
                continue
        elif min_tuple is not None and vt[:2] < min_tuple:
            continue
        candidates.append((vt, entry))

    if not candidates:
        raise ValueError(
            f"No active kernel release matched channel={channel!r}, "
            f"target_stream={target_stream!r}, min_series={min_series!r}"
        )

    selected_vt, selected = max(candidates, key=lambda item: item[0])
    selected_ver = str(selected["version"])
    released_obj = selected.get("released")
    released_date = released_obj.get("isodate") if isinstance(released_obj, dict) else released_obj
    ignored = sorted(
        (
            {"version": str(e["version"]), "moniker": str(e.get("moniker", ""))}
            for vt, e in parsed_entries
            if vt > selected_vt
        ),
        key=lambda item: _parse_version_tuple(item["version"]),
        reverse=True,
    )
    return {
        "channel": channel,
        "version": selected_ver,
        "series": _series_of(selected_ver),
        "moniker": str(selected.get("moniker", "")),
        "source": str(selected.get("source") or _default_tarball_url(selected_ver)),
        "released": released_date,
        "ignored_newer_non_lts": ignored,
    }


def fetch_kernel_releases_feed(feed_url: str = DEFAULT_RELEASES_FEED_URL) -> dict[str, Any]:
    with urllib.request.urlopen(feed_url, timeout=30) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Expected JSON object from {feed_url}")
    return data


def fetch_kernel_tarball_sha256(version: str) -> str:
    major = _parse_version_tuple(version)[0]
    sums_url = f"https://cdn.kernel.org/pub/linux/kernel/v{major}.x/sha256sums.asc"
    with urllib.request.urlopen(sums_url, timeout=30) as resp:
        body = resp.read().decode("utf-8", errors="replace")
    pat = re.compile(rf"^([0-9a-fA-F]{{64}})\s+linux-{re.escape(version)}\.tar\.xz$", re.MULTILINE)
    match = pat.search(body)
    if match is None:
        raise ValueError(f"SHA256 entry for linux-{version}.tar.xz not found at {sums_url}")
    return match.group(1).lower()


def _ls_remote_head(url: str, branch: str) -> str | None:
    res = _run(["git", "ls-remote", url, f"refs/heads/{branch}"], check=False)
    if res.returncode != 0 or not res.stdout.strip():
        return None
    return res.stdout.strip().split()[0]


def _ls_remote_latest_tag(url: str, tag_pattern: str = r"^[0-9]{8}$") -> tuple[str, str] | None:
    res = _run(["git", "ls-remote", "--tags", url], check=False)
    if res.returncode != 0 or not res.stdout.strip():
        return None
    matcher = re.compile(tag_pattern)
    tags: dict[str, str] = {}
    peeled: dict[str, str] = {}
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        sha, ref = parts[0], parts[1]
        if not ref.startswith("refs/tags/"):
            continue
        tag = ref.removeprefix("refs/tags/")
        if tag.endswith("^{}"):
            base = tag[:-3]
            if matcher.fullmatch(base):
                peeled[base] = sha
        elif matcher.fullmatch(tag):
            tags[tag] = sha
    merged = {tag: peeled.get(tag, sha) for tag, sha in tags.items()}
    if not merged:
        return None
    latest = sorted(merged.keys())[-1]
    return latest, merged[latest]


def check_upstream_updates(
    repo_root: Path,
    *,
    channel: str | None = None,
    target_stream: str | None = None,
    target_version: str | None = None,
    min_series: str | None = None,
    releases_payload: dict[str, Any] | None = None,
    check_git_remotes: bool = True,
) -> dict[str, Any]:
    """Compare locked upstreams against kernel.org under tracking_policy and git remotes."""
    lock = load_upstreams(repo_root)
    base_policy = dict(lock.get("tracking_policy") or {})
    eff_channel = channel or str(base_policy.get("kernel_channel") or "latest-lts")
    eff_stream = target_stream if target_stream is not None else base_policy.get("target_stream")
    eff_version = (
        target_version if target_version is not None else base_policy.get("target_version")
    )
    eff_min_series = (
        min_series if min_series is not None else base_policy.get("min_kernel_series", "6.18")
    )
    feed_url = str(base_policy.get("releases_feed_url") or DEFAULT_RELEASES_FEED_URL)

    payload = releases_payload if releases_payload is not None else fetch_kernel_releases_feed(
        feed_url
    )
    selected = select_target_kernel_release(
        payload,
        channel=eff_channel,
        target_stream=str(eff_stream) if eff_stream is not None else None,
        target_version=str(eff_version) if eff_version is not None else None,
        min_series=str(eff_min_series) if eff_min_series is not None else None,
    )

    upstreams = lock.get("upstreams", {})
    kernel_checks: list[dict[str, Any]] = []
    git_checks: list[dict[str, Any]] = []
    for name, info in upstreams.items():
        if not isinstance(info, dict) or not info.get("enabled", True):
            continue
        if info.get("role") == "kernel-base":
            locked_ver = str(info.get("version") or "")
            locked_series = str(
                info.get("series") or (_series_of(locked_ver) if locked_ver else "")
            )
            sel_ver = str(selected["version"])
            sel_series = str(selected["series"])
            kernel_checks.append(
                {
                    "name": name,
                    "locked_version": locked_ver,
                    "locked_series": locked_series,
                    "selected_version": sel_ver,
                    "selected_series": sel_series,
                    "selected_moniker": selected["moniker"],
                    "update_available": locked_ver != sel_ver,
                    "series_changed": bool(locked_series and locked_series != sel_series),
                }
            )
        elif check_git_remotes and info.get("tracking_mode") == "release-tag":
            locked_ver = str(info.get("version") or "")
            locked_commit = str(info.get("commit") or locked_ver)
            tag_info = _ls_remote_latest_tag(
                str(info["url"]),
                str(info.get("tag_pattern") or r"^[0-9]{8}$"),
            )
            if tag_info is None:
                remote_commit = None
                status = "unreachable"
                remote_tag = None
            else:
                remote_tag, remote_sha = tag_info
                remote_commit = f"{remote_tag}@{remote_sha}"
                status = "up-to-date" if remote_tag == locked_ver else "update-available"
            git_checks.append(
                {
                    "name": name,
                    "branch": f"tag:{locked_ver}",
                    "locked_commit": locked_commit,
                    "remote_commit": remote_commit,
                    "remote_tag": remote_tag,
                    "status": status,
                }
            )
        elif check_git_remotes and info.get("branch") and info.get("commit"):
            locked_commit = str(info["commit"])
            remote_commit = _ls_remote_head(str(info["url"]), str(info["branch"]))
            if remote_commit is None:
                status = "unreachable"
            elif remote_commit == locked_commit:
                status = "up-to-date"
            else:
                status = "update-available"
            git_checks.append(
                {
                    "name": name,
                    "branch": str(info["branch"]),
                    "locked_commit": locked_commit,
                    "remote_commit": remote_commit,
                    "status": status,
                }
            )

    return {
        "policy": {
            "kernel_channel": eff_channel,
            "releases_feed_url": feed_url,
            "min_kernel_series": eff_min_series,
            "target_stream": eff_stream,
            "target_version": eff_version,
        },
        "selected_kernel": selected,
        "kernel_upstreams": kernel_checks,
        "git_upstreams": git_checks,
    }


def configure_kernel_tracking(
    repo_root: Path,
    *,
    channel: str | None = None,
    target_stream: str | None = None,
    clear_stream: bool = False,
    target_version: str | None = None,
    clear_version: bool = False,
    min_series: str | None = None,
    sync_lock: bool = False,
    upstream_name: str = "linux-6.18",
    releases_payload: dict[str, Any] | None = None,
    sha256_override: str | None = None,
) -> dict[str, Any]:
    """Update tracking_policy in upstreams.lock.yaml and optionally sync the locked kernel."""
    lock_path = repo_root / "upstreams.lock.yaml"
    lock = load_upstreams(repo_root)
    policy = dict(lock.get("tracking_policy") or {})

    if channel is not None:
        if channel not in VALID_KERNEL_CHANNELS:
            raise ValueError(
                f"Unsupported kernel_channel {channel!r}; expected one of {VALID_KERNEL_CHANNELS}"
            )
        policy["kernel_channel"] = channel
    policy.setdefault("kernel_channel", "latest-lts")
    policy.setdefault("releases_feed_url", DEFAULT_RELEASES_FEED_URL)
    policy.setdefault("debian_channel", "stable-and-lts")

    if clear_stream:
        policy["target_stream"] = None
    elif target_stream is not None:
        policy["target_stream"] = target_stream

    if clear_version:
        policy["target_version"] = None
    elif target_version is not None:
        policy["target_version"] = target_version

    if min_series is not None:
        policy["min_kernel_series"] = min_series

    eff_channel = str(policy["kernel_channel"])
    if eff_channel == "pinned-lts" and not policy.get("target_stream"):
        raise ValueError("target_stream is required when setting kernel_channel='pinned-lts'")
    if eff_channel == "pinned" and not policy.get("target_version"):
        raise ValueError("target_version is required when setting kernel_channel='pinned'")

    upstreams = lock.get("upstreams", {})
    if upstream_name not in upstreams:
        raise KeyError(f"Unknown upstream '{upstream_name}' in {lock_path}")
    entry = dict(upstreams[upstream_name])
    if eff_channel in ("latest-lts", "pinned-lts"):
        entry["channel"] = "longterm"
    elif eff_channel == "stable":
        entry["channel"] = "stable"
    elif eff_channel == "mainline":
        entry["channel"] = "mainline"

    synced_kernel: dict[str, Any] | None = None
    if sync_lock:
        feed_url = str(policy.get("releases_feed_url") or DEFAULT_RELEASES_FEED_URL)
        payload = releases_payload if releases_payload is not None else fetch_kernel_releases_feed(
            feed_url
        )
        selected = select_target_kernel_release(
            payload,
            channel=eff_channel,
            target_stream=(
                str(policy["target_stream"]) if policy.get("target_stream") is not None else None
            ),
            target_version=(
                str(policy["target_version"]) if policy.get("target_version") is not None else None
            ),
            min_series=(
                str(policy["min_kernel_series"])
                if policy.get("min_kernel_series") is not None
                else None
            ),
        )
        sel_ver = str(selected["version"])
        sel_series = str(selected["series"])
        tarball_sha = sha256_override or fetch_kernel_tarball_sha256(sel_ver)
        entry["version"] = sel_ver
        entry["series"] = sel_series
        entry["branch"] = (
            "master" if selected["moniker"] == "mainline" else f"linux-{sel_series}.y"
        )
        entry["tag_pattern"] = f"v{sel_series}.*"
        entry["tarball_url"] = str(selected["source"])
        entry["sha256"] = tarball_sha
        if eff_channel == "pinned":
            entry["channel"] = (
                "longterm"
                if selected["moniker"] == "longterm"
                else str(selected["moniker"])
            )
        synced_kernel = {
            **selected,
            "sha256": tarball_sha,
        }
        for kmod_pkg in ("airoha-pon-modules", "airoha-mt76-modules"):
            manifest_path = repo_root / "packages" / kmod_pkg / "package.yaml"
            if not manifest_path.is_file():
                continue
            m_text = manifest_path.read_text(encoding="utf-8")
            m_text = re.sub(
                r'^version:\s*"[^"]+"$',
                f'version: "{sel_ver}-1"',
                m_text,
                count=1,
                flags=re.MULTILINE,
            )
            m_text = re.sub(
                r"linux-image-[0-9]+\.[0-9]+(?:\.[0-9]+)?-dros-an7581",
                f"linux-image-{sel_ver}-dros-an7581",
                m_text,
            )
            manifest_path.write_text(m_text, encoding="utf-8")

    upstreams[upstream_name] = entry
    lock["tracking_policy"] = policy
    lock["upstreams"] = upstreams
    lock_path.write_text(
        yaml.safe_dump(lock, sort_keys=False, allow_unicode=True),
        encoding="utf-8",
    )
    return {
        "upstream": upstream_name,
        "tracking_policy": policy,
        "synced_kernel": synced_kernel,
    }


def build_upstream_status(repo_root: Path) -> dict[str, Any]:
    lock = load_upstreams(repo_root)
    upstreams = lock.get("upstreams", {})
    entries: list[dict[str, Any]] = []
    for name, info in upstreams.items():
        entries.append(
            {
                "name": name,
                "role": info.get("role", ""),
                "channel": info.get("channel"),
                "version": info.get("version"),
                "url": info.get("url", ""),
                "branch": info.get("branch"),
                "commit": info.get("commit"),
                "enabled": info.get("enabled", True),
            }
        )

    patch_queues: dict[str, list[dict[str, Any]]] = {}
    for target_dir in sorted((repo_root / "targets").glob("*/*/patches/*")):
        if not target_dir.is_dir():
            continue
        rel = target_dir.relative_to(repo_root).as_posix()
        patch_queues[rel] = [
            {
                "layer": status.layer,
                "patch_count": status.patch_count,
                "provenance_count": status.provenance_count,
            }
            for status in scan_patch_queue(target_dir)
        ]

    return {
        "updated_at": lock.get("updated_at"),
        "tracking_policy": lock.get("tracking_policy", {}),
        "upstreams": entries,
        "patch_queues": patch_queues,
    }
