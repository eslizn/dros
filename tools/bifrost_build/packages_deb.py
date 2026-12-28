"""Build target-native Debian (.deb) userspace packages for Bifrost OS."""

from __future__ import annotations

import os
import shutil
import subprocess
from pathlib import Path
from typing import Any

import yaml

DEFAULT_OUT_DIR = Path("build/debs/userspace")
DEFAULT_CARGO = Path("/opt/cargo/bin/cargo")
DEFAULT_STRIP = "aarch64-linux-gnu-strip"
DEFAULT_LINKER = "aarch64-linux-gnu-gcc"
RUST_TARGET = "aarch64-unknown-linux-gnu"


def _load_package_manifest(pkg_dir: Path) -> dict[str, Any]:
    manifest = pkg_dir / "package.yaml"
    data = yaml.safe_load(manifest.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ValueError(f"Expected YAML mapping in {manifest}")
    return data


def _install_manifest_files(pkg_dir: Path, stage_dir: Path, manifest: dict[str, Any]) -> list[str]:
    """Copy files declared in package.yaml install entries; return conffile paths."""
    conffiles: list[str] = []
    for entry in manifest.get("install", []):
        src = pkg_dir / str(entry["src"])
        dest_abs = str(entry["dest"])
        mode = int(str(entry["mode"]), 8)
        if not src.is_file():
            raise FileNotFoundError(f"Missing package source file: {src}")
        dest = stage_dir / dest_abs.lstrip("/")
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dest)
        os.chmod(dest, mode)
        if entry.get("conffile"):
            conffiles.append(dest_abs)
    return conffiles


def _write_debian_metadata(
    stage_dir: Path,
    *,
    name: str,
    version: str,
    arch: str,
    description: str,
    depends: list[str],
    conffiles: list[str] | None = None,
) -> None:
    debian_dir = stage_dir / "DEBIAN"
    debian_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(debian_dir, 0o755)

    lines = [
        f"Package: {name}",
        f"Version: {version}",
        "Section: net",
        "Priority: optional",
        f"Architecture: {arch}",
        "Maintainer: Bifrost OS Maintainers <maintainers@bifrost.invalid>",
    ]
    if depends:
        lines.append(f"Depends: {', '.join(depends)}")
    lines.append(f"Description: {description}")
    (debian_dir / "control").write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.chmod(debian_dir / "control", 0o644)

    if conffiles:
        (debian_dir / "conffiles").write_text("\n".join(conffiles) + "\n", encoding="utf-8")
        os.chmod(debian_dir / "conffiles", 0o644)


def _dpkg_deb_build(stage_dir: Path, out_deb: Path) -> Path:
    out_deb.parent.mkdir(parents=True, exist_ok=True)
    if out_deb.exists():
        out_deb.unlink()
    subprocess.run(
        ["dpkg-deb", "--root-owner-group", "--build", str(stage_dir), str(out_deb)],
        check=True,
    )
    return out_deb


def _resolve_cargo() -> str:
    if DEFAULT_CARGO.is_file():
        return str(DEFAULT_CARGO)
    found = shutil.which("cargo")
    if found:
        return found
    raise FileNotFoundError("cargo binary not found (checked /opt/cargo/bin/cargo and PATH)")


def _apply_patch_in_dir(patch_file: Path, src_dir: Path) -> None:
    patch_abs = patch_file.resolve()
    subprocess.run(
        ["patch", "-p1", "--batch", "--fuzz=0", "--dry-run", "-i", str(patch_abs)],
        cwd=src_dir,
        check=True,
    )
    subprocess.run(
        ["patch", "-p1", "--batch", "--fuzz=0", "-i", str(patch_abs)],
        cwd=src_dir,
        check=True,
    )


def _build_rust_binary(
    crate_dir: Path,
    bin_name: str,
    target_dir: Path,
    *,
    cargo_bin: str,
    linker: str = DEFAULT_LINKER,
) -> Path:
    env = os.environ.copy()
    env["CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER"] = linker
    resolved_target_dir = target_dir.resolve()
    env["CARGO_TARGET_DIR"] = str(resolved_target_dir)
    # Keep Rust crates offline-friendly only when already cached; otherwise cargo fetches crates.
    subprocess.run(
        [cargo_bin, "build", "--release", "--locked", "--target", RUST_TARGET],
        cwd=crate_dir,
        env=env,
        check=True,
    )
    built = resolved_target_dir / RUST_TARGET / "release" / bin_name
    if not built.is_file():
        raise FileNotFoundError(f"Expected compiled Rust binary not found: {built}")
    return built


def build_airoha_pon_userspace_deb(
    repo_root: Path,
    out_dir: Path | None = None,
    *,
    work_dir: Path | None = None,
    source_dir: Path | None = None,
) -> Path:
    """Patch openwrt-pon-userspace in a build copy, cross-compile Rust bins, and pack .deb."""
    pkg_dir = repo_root / "packages" / "airoha-pon-userspace"
    manifest = _load_package_manifest(pkg_dir)
    name = str(manifest["name"])
    version = str(manifest["version"])
    arch = str(manifest["arch"])
    depends = [str(d) for d in manifest.get("depends", [])]
    description = str(manifest["description"])

    src_origin = source_dir or (repo_root / "build" / "sources" / "openwrt-pon-userspace")
    if not src_origin.is_dir():
        raise FileNotFoundError(f"Upstream source directory missing: {src_origin}")

    build_base = work_dir or (repo_root / "build" / "userspace")
    src_copy = build_base / "openwrt-pon-userspace"
    cargo_target_dir = build_base / "cargo-target"
    stage_dir = build_base / f"stage-{name}"

    for path in (src_copy, stage_dir):
        if path.exists():
            shutil.rmtree(path)
    build_base.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_origin, src_copy, ignore=shutil.ignore_patterns(".git"))

    for patch_rel in manifest.get("patches", []):
        if str(patch_rel).endswith(".patch"):
            _apply_patch_in_dir(pkg_dir / str(patch_rel), src_copy)

    cargo_bin = _resolve_cargo()
    pond_bin = _build_rust_binary(
        src_copy / "airoha-pon-daemons" / "src",
        "airoha-pond",
        cargo_target_dir,
        cargo_bin=cargo_bin,
    )
    ponctl_bin = _build_rust_binary(
        src_copy / "airoha-ponctl" / "src",
        "ponctl",
        cargo_target_dir,
        cargo_bin=cargo_bin,
    )

    stage_dir.mkdir(parents=True, exist_ok=True)
    usr_sbin = stage_dir / "usr" / "sbin"
    usr_bin = stage_dir / "usr" / "bin"
    usr_sbin.mkdir(parents=True, exist_ok=True)
    usr_bin.mkdir(parents=True, exist_ok=True)

    dest_pond = usr_sbin / "airoha-pond"
    dest_ponctl = usr_sbin / "ponctl"
    shutil.copy2(pond_bin, dest_pond)
    shutil.copy2(ponctl_bin, dest_ponctl)
    os.chmod(dest_pond, 0o755)
    os.chmod(dest_ponctl, 0o755)

    strip_bin = shutil.which(DEFAULT_STRIP)
    if strip_bin:
        subprocess.run([strip_bin, str(dest_pond), str(dest_ponctl)], check=True)

    pondctl_link = usr_bin / "pondctl"
    pondctl_link.symlink_to("../sbin/airoha-pond")

    conffiles = _install_manifest_files(pkg_dir, stage_dir, manifest)
    _write_debian_metadata(
        stage_dir,
        name=name,
        version=version,
        arch=arch,
        description=description,
        depends=depends,
        conffiles=conffiles,
    )

    final_out = out_dir or (repo_root / DEFAULT_OUT_DIR)
    return _dpkg_deb_build(stage_dir, final_out / f"{name}_{version}_{arch}.deb")


def build_script_deb(
    repo_root: Path,
    package_name: str,
    out_dir: Path | None = None,
    *,
    work_dir: Path | None = None,
) -> Path:
    """Package a pure-script/config directory under packages/<package_name>/ into a .deb."""
    pkg_dir = repo_root / "packages" / package_name
    manifest = _load_package_manifest(pkg_dir)
    name = str(manifest["name"])
    version = str(manifest["version"])
    arch = str(manifest["arch"])
    depends = [str(d) for d in manifest.get("depends", [])]
    description = str(manifest["description"])

    build_base = work_dir or (repo_root / "build" / "userspace")
    stage_dir = build_base / f"stage-{name}"
    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)

    conffiles = _install_manifest_files(pkg_dir, stage_dir, manifest)
    _write_debian_metadata(
        stage_dir,
        name=name,
        version=version,
        arch=arch,
        description=description,
        depends=depends,
        conffiles=conffiles,
    )

    final_out = out_dir or (repo_root / DEFAULT_OUT_DIR)
    return _dpkg_deb_build(stage_dir, final_out / f"{name}_{version}_{arch}.deb")


def build_initramfs_overlay_ubi_deb(repo_root: Path, out_dir: Path | None = None) -> Path:
    return build_script_deb(repo_root, "initramfs-overlay-ubi", out_dir=out_dir)


def build_fit_ubi_upgrade_deb(repo_root: Path, out_dir: Path | None = None) -> Path:
    return build_script_deb(repo_root, "fit-ubi-upgrade", out_dir=out_dir)


def build_userspace_packages(repo_root: Path, out_dir: Path | None = None) -> list[Path]:
    """Build all 3 Bifrost userspace .deb packages into build/debs/userspace/."""
    final_out = out_dir or (repo_root / DEFAULT_OUT_DIR)
    return [
        build_airoha_pon_userspace_deb(repo_root, out_dir=final_out),
        build_initramfs_overlay_ubi_deb(repo_root, out_dir=final_out),
        build_fit_ubi_upgrade_deb(repo_root, out_dir=final_out),
    ]
