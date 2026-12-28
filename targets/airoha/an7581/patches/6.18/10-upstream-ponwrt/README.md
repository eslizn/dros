# `10-upstream-ponwrt/` (Linux 6.18)

存放从 `pbs05/ponwrt` (`target/linux/airoha/patches-6.18/`) 自动抽取清洗的 SoC、NPU PPE、PCS、PON 通路与并行 NAND 补丁。

- 溯源规范：每枚导入的补丁头部须附带 `X-Upstream-Source: pbs05/ponwrt` 与 `X-Upstream-Commit: <sha>`。
- 零偏移规范：所有补丁必须以 `git apply --check` 零 fuzz、零 offset 通过。
