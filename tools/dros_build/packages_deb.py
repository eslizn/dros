"""Build target-native Debian (.deb) userspace packages for DROS."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path
from typing import Any

import yaml

DEFAULT_OUT_DIR = Path("build/debs/userspace")
DEFAULT_CC = "aarch64-linux-gnu-gcc"
DEFAULT_STRIP = "aarch64-linux-gnu-strip"
MAX_TARGET_GLIBC: tuple[int, int] = (2, 36)
_GLIBC_VER_RE = re.compile(r"GLIBC_(\d+)\.(\d+)")


def verify_max_glibc_version(
    elf_path: Path,
    max_version: tuple[int, int] = MAX_TARGET_GLIBC,
) -> tuple[int, int]:
    """Fail if an ELF dynamic symbol table requires a glibc newer than max_version."""
    readelf = shutil.which("readelf") or shutil.which("aarch64-linux-gnu-readelf")
    if readelf:
        cmd = [readelf, "--dyn-syms", "-W", str(elf_path)]
    else:
        objdump = shutil.which("objdump") or shutil.which("aarch64-linux-gnu-objdump")
        if not objdump:
            raise FileNotFoundError("Neither readelf nor objdump is available to audit GLIBC ABI")
        cmd = [objdump, "-T", str(elf_path)]

    proc = subprocess.run(cmd, check=True, capture_output=True, text=True)
    versions = [
        (int(m.group(1)), int(m.group(2)))
        for m in _GLIBC_VER_RE.finditer(proc.stdout)
    ]
    if not versions:
        return (0, 0)
    highest = max(versions)
    if highest > max_version:
        bad = sorted({v for v in versions if v > max_version})
        bad_str = ", ".join(f"GLIBC_{maj}.{minor}" for maj, minor in bad)
        raise RuntimeError(
            f"{elf_path.name} requires {bad_str} "
            f"(> {max_version[0]}.{max_version[1]} supported by Debian 12 bookworm)"
        )
    return highest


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
        "Maintainer: DROS Maintainers <maintainers@dros.invalid>",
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


def build_pon_userspace_deb(
    repo_root: Path,
    out_dir: Path | None = None,
    *,
    work_dir: Path | None = None,
    source_dir: Path | None = None,
    cc: str = DEFAULT_CC,
    strip: str | None = DEFAULT_STRIP,
) -> Path:
    """Build pure-C11 pon-userspace in a staging copy and pack pon-userspace .deb."""
    pkg_dir = repo_root / "packages" / "pon-userspace"
    manifest = _load_package_manifest(pkg_dir)
    name = str(manifest["name"])
    version = str(manifest["version"])
    arch = str(manifest["arch"])
    depends = [str(d) for d in manifest.get("depends", [])]
    description = str(manifest["description"])

    src_origin = source_dir or pkg_dir
    if not src_origin.is_dir():
        raise FileNotFoundError(f"PON userspace source directory missing: {src_origin}")

    build_base = work_dir or (repo_root / "build" / "userspace")
    src_copy = build_base / "pon-userspace"
    stage_dir = build_base / f"stage-{name}"

    for path in (src_copy, stage_dir):
        if path.exists():
            shutil.rmtree(path)
    build_base.mkdir(parents=True, exist_ok=True)
    shutil.copytree(
        src_origin,
        src_copy,
        ignore=shutil.ignore_patterns(".git", "build", "build-test"),
    )

    subprocess.run(["make", f"CC={cc}", "all"], cwd=src_copy, check=True)

    pond_bin = src_copy / "build" / "pond"
    ponctl_bin = src_copy / "build" / "ponctl"
    for built in (pond_bin, ponctl_bin):
        if not built.is_file():
            raise FileNotFoundError(f"Expected compiled C binary not found: {built}")

    usr_sbin = stage_dir / "usr" / "sbin"
    usr_bin = stage_dir / "usr" / "bin"
    usr_sbin.mkdir(parents=True, exist_ok=True)
    usr_bin.mkdir(parents=True, exist_ok=True)

    dest_pond = usr_sbin / "pond"
    dest_ponctl = usr_sbin / "ponctl"
    shutil.copy2(pond_bin, dest_pond)
    shutil.copy2(ponctl_bin, dest_ponctl)
    os.chmod(dest_pond, 0o755)
    os.chmod(dest_ponctl, 0o755)

    if strip:
        strip_bin = shutil.which(strip)
        if strip_bin:
            subprocess.run([strip_bin, str(dest_pond), str(dest_ponctl)], check=True)

    verify_max_glibc_version(dest_pond)
    verify_max_glibc_version(dest_ponctl)

    pondctl_link = usr_bin / "pondctl"
    pondctl_link.symlink_to("../sbin/ponctl")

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


def build_router_buttons_deb(
    repo_root: Path,
    out_dir: Path | None = None,
    *,
    work_dir: Path | None = None,
    source_dir: Path | None = None,
    cc: str = DEFAULT_CC,
    strip: str | None = DEFAULT_STRIP,
) -> Path:
    """Build pure-C11 router-buttons daemon and pack router-buttons .deb."""
    pkg_dir = repo_root / "packages" / "router-buttons"
    manifest = _load_package_manifest(pkg_dir)
    name = str(manifest["name"])
    version = str(manifest["version"])
    arch = str(manifest["arch"])
    depends = [str(d) for d in manifest.get("depends", [])]
    description = str(manifest["description"])

    src_origin = source_dir or pkg_dir
    if not src_origin.is_dir():
        raise FileNotFoundError(f"router-buttons source directory missing: {src_origin}")

    build_base = work_dir or (repo_root / "build" / "userspace")
    src_copy = build_base / "router-buttons"
    stage_dir = build_base / f"stage-{name}"

    for path in (src_copy, stage_dir):
        if path.exists():
            shutil.rmtree(path)
    build_base.mkdir(parents=True, exist_ok=True)
    shutil.copytree(
        src_origin,
        src_copy,
        ignore=shutil.ignore_patterns(".git", "build", "build-test"),
    )

    subprocess.run(["make", f"CC={cc}", "all"], cwd=src_copy, check=True)

    daemon_bin = src_copy / "build" / "router-buttond"
    if not daemon_bin.is_file():
        raise FileNotFoundError(f"Expected compiled C binary not found: {daemon_bin}")

    usr_libexec = stage_dir / "usr" / "libexec"
    usr_libexec.mkdir(parents=True, exist_ok=True)
    dest_daemon = usr_libexec / "router-buttond"
    shutil.copy2(daemon_bin, dest_daemon)
    os.chmod(dest_daemon, 0o755)

    if strip:
        strip_bin = shutil.which(strip)
        if strip_bin:
            subprocess.run([strip_bin, str(dest_daemon)], check=True)

    verify_max_glibc_version(dest_daemon)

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


def build_userspace_packages(repo_root: Path, out_dir: Path | None = None) -> list[Path]:
    """Build all 4 DROS userspace .deb packages into build/debs/userspace/."""
    final_out = out_dir or (repo_root / DEFAULT_OUT_DIR)
    return [
        build_pon_userspace_deb(repo_root, out_dir=final_out),
        build_router_buttons_deb(repo_root, out_dir=final_out),
        build_initramfs_overlay_ubi_deb(repo_root, out_dir=final_out),
        build_fit_ubi_upgrade_deb(repo_root, out_dir=final_out),
    ]
