"""Upstream lock inspection and 3-layer Zero-Fuzz patch queue scanner."""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from bifrost_build.loader import load_upstreams

PATCH_LAYERS = ("00-mainline-backports", "10-upstream-ponwrt", "20-custom")
UPSTREAM_COMMIT_RE = re.compile(r"^X-Upstream-Commit:\s*([0-9a-fA-F]{7,40})\s*$", re.MULTILINE)


@dataclass(frozen=True)
class PatchLayerStatus:
    layer: str
    patch_count: int
    provenance_count: int
    patches: list[str]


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
            1 for name in patches if parse_upstream_commit(layer_dir / name) is not None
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


def build_upstream_status(repo_root: Path) -> dict[str, Any]:
    lock = load_upstreams(repo_root)
    upstreams = lock.get("upstreams", {})
    entries: list[dict[str, Any]] = []
    for name, info in upstreams.items():
        entries.append(
            {
                "name": name,
                "role": info.get("role", ""),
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
        "upstreams": entries,
        "patch_queues": patch_queues,
    }
