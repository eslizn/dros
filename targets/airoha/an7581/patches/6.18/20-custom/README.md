# `20-custom/` (Linux 6.18)

存放 Bifrost OS 自身维护的极少量定制内核补丁（保持尽可能薄）。

- 已刻意排除 OpenWrt 的 `fitblk.c`（`510-block-add-uImage.FIT-subimage-block-driver.patch`），统一使用主线内核原生 `CONFIG_MTD_UBI_BLOCK=y` + `losetup -r -o` 挂载 FIT 内嵌 SquashFS。
- 后续仅存放如板级 SLIC/VoIP 适配或 Debian 内核打包所需的小型修正补丁。
