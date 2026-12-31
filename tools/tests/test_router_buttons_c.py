"""Run pure-C11 router-buttons host unit tests with ASan and UBSan."""

from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
BTN_PKG_DIR = REPO_ROOT / "packages" / "router-buttons"


def test_router_buttons_c_asan_ubsan() -> None:
    if not shutil.which("gcc") or not shutil.which("make"):
        pytest.skip("requires host gcc and make")
    if not (BTN_PKG_DIR / "Makefile").is_file():
        pytest.fail(f"Missing Makefile: {BTN_PKG_DIR / 'Makefile'}")

    res = subprocess.run(
        ["make", "-C", str(BTN_PKG_DIR), "test-asan"],
        check=False,
        capture_output=True,
        text=True,
    )
    assert res.returncode == 0, (
        f"router-buttons ASan/UBSan tests failed (rc={res.returncode})\n"
        f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
    )
