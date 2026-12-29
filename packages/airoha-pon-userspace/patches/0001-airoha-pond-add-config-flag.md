# Patch Spec: `0001-airoha-pond-add-config-flag`

- **Target upstream**: `pbs05/openwrt-pon-userspace`
- **Target file**: `airoha-pon-daemons/src/src/agent.rs` (`execute_daemon()`)
- **Purpose**: Allow `airoha-pond` to read the vendor-scoped Debian FHS configuration file `/etc/airoha-pon/pon.conf` without keeping OpenWrt's `/etc/config/pon` or occupying generic `/etc/pon/`.
- **Rationale**: `run_line(config_path: &Path, line_name: &str)` already accepts a `Path`; only `execute_daemon()` hardcodes `Path::new("/etc/config/pon")`.

## Minimal Change (~5 lines)

```rust
fn execute_daemon(arguments: &[String]) -> io::Result<()> {
    match arguments {
        [flag, line] if flag == "--line" => run_line(Path::new("/etc/airoha-pon/pon.conf"), line),
        [cflag, path, flag, line] if cflag == "--config" && flag == "--line" => {
            run_line(Path::new(path), line)
        }
        _ => Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "usage: airoha-pond [--config PATH] --line NAME",
        )),
    }
}
```
