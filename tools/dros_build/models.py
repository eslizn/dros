"""Data models for DROS declarative configuration."""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


@dataclass(frozen=True)
class GateConfig:
    max_fit_size_mib: int
    max_uncompressed_kernel_mib: int


@dataclass(frozen=True)
class KernelStream:
    id: str
    tier: int
    enabled: bool
    upstream: str
    patch_dir: str
    description: str = ""


@dataclass(frozen=True)
class SuiteEntry:
    id: str
    codename: str
    release: str
    enabled: bool
    tier: int


@dataclass(frozen=True)
class MatrixBoardEntry:
    id: str
    path: str
    enabled: bool


@dataclass(frozen=True)
class MatrixConfig:
    gates: GateConfig
    kernel_streams: list[KernelStream]
    debian_suites: list[SuiteEntry]
    boards: list[MatrixBoardEntry]


@dataclass(frozen=True)
class FeatureSpec:
    id: str
    description: str
    packages: list[str]
    replaces_packages: list[str] = field(default_factory=list)
    enable_services: list[str] = field(default_factory=list)
    kconfig_fragment: str = ""
    rootfs_dir: Path | None = None
    enabled_by_default: bool = True
    requires: list[str] = field(default_factory=list)


@dataclass(frozen=True)
class ResolvedBoard:
    id: str
    vendor: str
    model: str
    variant: str
    target_family: str
    target_subtarget: str
    arch: str
    kernel_loadaddr: str
    dtb: str
    dt_overlays: list[str]
    max_fit_size_mib: int
    max_uncompressed_kernel_mib: int
    flash: dict[str, Any]
    nvmem: dict[str, Any]
    network: dict[str, Any]
    capabilities: list[str]
    packages: list[str]
    enable_services: list[str]
    kconfig_fragments: list[str]
    rootfs_dirs: list[Path]
    source_path: Path
