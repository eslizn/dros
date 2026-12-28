# `00-mainline-backports/` (Linux 6.18)

存放从更高版本 Linux 主线（如 `v6.19+` / `v7.x`）预合入的 Airoha AN7581 基础驱动修复补丁。

- 同步规则：当 `linux-6.18.y` 新小版本已吸收对应修复（`git apply --reverse --check` 命中）时，由流水线自动剔除归档。
- 文件命名：`NNN-vX.Y-<subsystem>-<summary>.patch`
