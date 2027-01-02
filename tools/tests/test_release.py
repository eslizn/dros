"""Unit tests for automated release planning, composite versioning, and release.yml workflow."""

from __future__ import annotations

import json
import subprocess
import tarfile
from pathlib import Path
from typing import Any

import pytest
import yaml

from dros_build import cli
from dros_build.fit_image import MIB
from dros_build.loader import build_matrix_plan
from dros_build.release import (
    classify_release_tag,
    filter_matrix_plan,
    prepare_release_bundle,
    resolve_release_policy,
    resolve_release_version,
)

REPO_ROOT = Path(__file__).resolve().parents[2]


def _write_fake_matrix_artifacts(
    base_dir: Path,
    *,
    version_label: str | None = None,
) -> tuple[Path, Path, Path]:
    plan = build_matrix_plan(REPO_ROOT)
    images_dir = base_dir / "images"
    for job in plan["image_jobs"]:
        # Simulate nested actions/download-artifact@v8 directory layout.
        art_dir = (
            images_dir
            / f"dros-release-image-{job['board']}-{job['suite']}-{job['kernel_stream']}"
        )
        art_dir.mkdir(parents=True, exist_ok=True)
        if version_label:
            fname = f"dros-{version_label}-{job['board']}.itb"
        else:
            fname = f"dros-{job['suite']}-{job['kernel_stream']}-{job['board']}.itb"
        (art_dir / fname).write_bytes(f"itb:{fname}\n".encode())

    kernel_root = base_dir / "kernel-art" / "dros-release-kernel-airoha-an7581-6.18"
    k_debs = kernel_root / "debs" / "kernel"
    u_debs = kernel_root / "debs" / "userspace"
    k_debs.mkdir(parents=True, exist_ok=True)
    u_debs.mkdir(parents=True, exist_ok=True)
    (k_debs / "linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb").write_bytes(b"kdeb")
    (k_debs / "airoha-pon-modules_6.18.71-1_arm64.deb").write_bytes(b"pondeb")
    (u_debs / "pon-userspace_0.4.0-1_arm64.deb").write_bytes(b"udeb")
    return images_dir, base_dir / "kernel-art", base_dir / "kernel-art"


def test_classify_release_tag() -> None:
    assert classify_release_tag("v0.1.0") == {
        "tag": "v0.1.0",
        "is_semver": True,
        "is_prerelease": False,
    }
    assert classify_release_tag("v0.1.0-rc.1") == {
        "tag": "v0.1.0-rc.1",
        "is_semver": True,
        "is_prerelease": True,
    }
    assert classify_release_tag("v1.2.3+build.4") == {
        "tag": "v1.2.3+build.4",
        "is_semver": True,
        "is_prerelease": False,
    }
    assert classify_release_tag("snapshot-20261229") == {
        "tag": "snapshot-20261229",
        "is_semver": False,
        "is_prerelease": True,
    }
    assert classify_release_tag("v0.1.0-deb12.15-k6.18.71") == {
        "tag": "v0.1.0-deb12.15-k6.18.71",
        "is_semver": True,
        "is_prerelease": False,
    }
    assert classify_release_tag("v0.1.0-rc1-deb12.15-k6.18.71") == {
        "tag": "v0.1.0-rc1-deb12.15-k6.18.71",
        "is_semver": True,
        "is_prerelease": True,
    }
    assert classify_release_tag("latest") == {
        "tag": "latest",
        "is_semver": False,
        "is_prerelease": True,
    }
    assert classify_release_tag("latest-deb12.15-k6.18.71") == {
        "tag": "latest-deb12.15-k6.18.71",
        "is_semver": False,
        "is_prerelease": True,
    }

    for bad in (
        "",
        " ",
        "../v1.0.0",
        "v1.0/bad",
        "v1 0",
        "v1..0",
        "v0.1.0-deb12.15-k6.18.71-deb12.15-k6.18.71",
    ):
        with pytest.raises(ValueError, match="Invalid release tag"):
            classify_release_tag(bad)

    with pytest.raises(ValueError, match="SemVer"):
        classify_release_tag("snapshot-1", require_semver=True)
    with pytest.raises(ValueError, match="SemVer"):
        classify_release_tag("latest-deb12.15-k6.18.71", require_semver=True)


def test_resolve_release_version_and_policy() -> None:
    push_comp = resolve_release_version(
        "v0.1.0-deb12.15-k6.18.71",
        event_name="push",
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert push_comp["release_tag"] == "v0.1.0-deb12.15-k6.18.71"
    assert push_comp["version_label"] == "v0.1.0-deb12.15-k6.18.71"
    assert push_comp["is_rolling_latest"] is False
    assert push_comp["cleanup_pushed_tag"] == ""

    push_short = resolve_release_version(
        "v0.1.0",
        event_name="push",
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert push_short["release_tag"] == "v0.1.0-deb12.15-k6.18.71"
    assert push_short["cleanup_pushed_tag"] == "v0.1.0"

    with pytest.raises(ValueError, match="kernel version"):
        resolve_release_version(
            "v0.1.0-deb12.15-k6.18.00",
            event_name="push",
            debian_version="12.15",
            kernel_version="6.18.71",
        )
    with pytest.raises(ValueError, match="Debian version"):
        resolve_release_version(
            "v0.1.0-deb12.99-k6.18.71",
            event_name="push",
            debian_version="12.15",
            kernel_version="6.18.71",
        )

    formal = resolve_release_policy(
        event_name="push",
        tag="v0.1.0",
        publish_mode="draft",
        skip_qemu=True,  # Must be ignored on tag push!
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert formal["tag"] == "v0.1.0-deb12.15-k6.18.71"
    assert formal["version_label"] == "v0.1.0-deb12.15-k6.18.71"
    assert formal["cleanup_pushed_tag"] == "v0.1.0"
    assert formal["should_publish"] is True
    assert formal["is_draft"] is False
    assert formal["is_prerelease"] is False
    assert formal["run_qemu"] is True

    pre = resolve_release_policy(
        event_name="push",
        tag="v0.1.0-rc1-deb12.15-k6.18.71",
        skip_qemu=True,
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert pre["should_publish"] is True
    assert pre["is_draft"] is False
    assert pre["is_prerelease"] is True
    assert pre["run_qemu"] is True
    assert pre["cleanup_pushed_tag"] == ""

    with pytest.raises(ValueError, match="v\\*"):
        resolve_release_policy(
            event_name="push",
            tag="release-1",
            debian_version="12.15",
            kernel_version="6.18.71",
        )

    manual_latest = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="",
        publish_mode="auto",
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert manual_latest["tag"] == "latest"
    assert manual_latest["version_label"] == "latest-deb12.15-k6.18.71"
    assert manual_latest["is_rolling_latest"] is True
    assert manual_latest["should_publish"] is True
    assert manual_latest["is_draft"] is False
    assert manual_latest["is_prerelease"] is True
    assert manual_latest["run_qemu"] is True

    manual_bare = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="0.1.0",
        publish_mode="auto",
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert manual_bare["tag"] == "v0.1.0-deb12.15-k6.18.71"
    assert manual_bare["is_draft"] is False
    assert manual_bare["is_prerelease"] is False

    manual_rc = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="0.1.0-rc1",
        publish_mode="auto",
        debian_version="12.15",
        kernel_version="6.18.71",
    )
    assert manual_rc["tag"] == "v0.1.0-rc1-deb12.15-k6.18.71"
    assert manual_rc["is_draft"] is False
    assert manual_rc["is_prerelease"] is True

    manual_draft = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="v0.1.0-beta1",
        publish_mode="draft",
        skip_qemu=False,
    )
    assert manual_draft["should_publish"] is True
    assert manual_draft["is_draft"] is True
    assert manual_draft["is_prerelease"] is True
    assert manual_draft["run_qemu"] is True

    manual_art = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="v0.1.0",
        publish_mode="artifacts-only",
        skip_qemu=True,
    )
    assert manual_art["should_publish"] is False
    assert manual_art["run_qemu"] is False

    manual_pre = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="v0.1.0",
        publish_mode="prerelease",
    )
    assert manual_pre["is_draft"] is False
    assert manual_pre["is_prerelease"] is True

    manual_rel = resolve_release_policy(
        event_name="workflow_dispatch",
        tag="v0.1.0-rc1",
        publish_mode="release",
    )
    assert manual_rel["is_draft"] is False
    assert manual_rel["is_prerelease"] is False

    with pytest.raises(ValueError, match="Invalid publish_mode"):
        resolve_release_policy(
            event_name="workflow_dispatch",
            tag="v0.1.0",
            publish_mode="invalid",
        )


def test_filter_matrix_plan() -> None:
    full = build_matrix_plan(REPO_ROOT)
    assert len(full["image_jobs"]) == 3
    assert len(full["kernel_jobs"]) == 1

    filtered = filter_matrix_plan(
        full,
        boards_csv="fiberhome_hg5382a",
        suites_csv="bookworm",
    )
    assert len(filtered["image_jobs"]) == 1
    assert filtered["image_jobs"][0]["board"] == "fiberhome_hg5382a"
    assert filtered["image_jobs"][0]["suite"] == "bookworm"
    assert len(filtered["kernel_jobs"]) == 1

    with pytest.raises(ValueError, match="Unknown board"):
        filter_matrix_plan(full, boards_csv="nonexistent_board")

    with pytest.raises(ValueError, match="Unknown suite"):
        filter_matrix_plan(full, suites_csv="trixie")

    with pytest.raises(ValueError, match="Unknown suite"):
        filter_matrix_plan(full, suites_csv="sid")


def test_prepare_release_bundle_reproducible_and_verified(tmp_path: Path) -> None:
    label = "v0.2.0-deb12.15-k6.18.71"
    images_dir, k_dir, u_dir = _write_fake_matrix_artifacts(tmp_path / "in", version_label=label)
    out1 = tmp_path / "out1"
    out2 = tmp_path / "out2"

    res1 = prepare_release_bundle(
        REPO_ROOT,
        tag=label,
        version_label=label,
        debian_version="12.15",
        images_dir=images_dir,
        kernel_deb_dir=k_dir,
        userspace_deb_dir=u_dir,
        out_dir=out1,
        commit_sha="abcdef1234567",
        qemu_verified=True,
    )
    res2 = prepare_release_bundle(
        REPO_ROOT,
        tag=label,
        version_label=label,
        debian_version="12.15",
        images_dir=images_dir,
        kernel_deb_dir=k_dir,
        userspace_deb_dir=u_dir,
        out_dir=out2,
        commit_sha="abcdef1234567",
        qemu_verified=True,
    )

    assert len(res1["images"]) == 3
    assert res1["missing_images"] == []
    assert res1["debs_archive"] is not None
    assert res1["debs_archive"]["filename"] == f"dros-debs-{label}-arm64.tar.gz"
    assert res1["debs_archive"]["sha256"] == res2["debs_archive"]["sha256"]
    assert res1["images"][0]["filename"] == f"dros-{label}-fiberhome_hg5382a.itb"

    arc_path = out1 / res1["debs_archive"]["filename"]
    with tarfile.open(arc_path, "r:gz") as tf:
        names = tf.getnames()
    assert names == [
        "kernel/airoha-pon-modules_6.18.71-1_arm64.deb",
        "kernel/linux-image-6.18.71-dros-an7581_6.18.71-1_arm64.deb",
        "userspace/pon-userspace_0.4.0-1_arm64.deb",
    ]

    manifest = json.loads((out1 / "release-manifest.json").read_text(encoding="utf-8"))
    assert manifest["schema_version"] == 1
    assert manifest["tag"] == label
    assert manifest["version_label"] == label
    assert manifest["debian_version"] == "12.15"
    assert manifest["kernel_version"] == "6.18.71"
    assert manifest["is_prerelease"] is False
    assert manifest["qemu_verified"] is True
    assert manifest["complete_matrix"] is True
    assert manifest["commit_sha"] == "abcdef1234567"
    assert len(manifest["images"]) == 3
    assert "linux-6.18" in manifest["upstreams"]

    notes = (out1 / "RELEASE_NOTES.md").read_text(encoding="utf-8")
    assert f"## DROS {label}" in notes
    assert "Debian `12.15`" in notes
    assert "PASS" in notes
    assert "sha256sum -c SHA256SUMS" in notes
    assert "ssh -tt root@192.168.1.1" in notes

    chk = subprocess.run(
        ["sha256sum", "-c", "SHA256SUMS"],
        cwd=out1,
        check=False,
        capture_output=True,
        text=True,
    )
    assert chk.returncode == 0, chk.stderr

    # Verify rolling `latest` accepts fallback local filenames and renames to versioned assets.
    legacy_imgs, legacy_k, legacy_u = _write_fake_matrix_artifacts(tmp_path / "legacy-in")
    latest_label = "latest-deb12.15-k6.18.71"
    latest_out = tmp_path / "latest-out"
    res_latest = prepare_release_bundle(
        REPO_ROOT,
        tag="latest",
        version_label=latest_label,
        debian_version="12.15",
        images_dir=legacy_imgs,
        kernel_deb_dir=legacy_k,
        userspace_deb_dir=legacy_u,
        out_dir=latest_out,
        qemu_verified=True,
    )
    assert res_latest["tag"] == "latest"
    assert res_latest["version_label"] == latest_label
    assert (latest_out / f"dros-{latest_label}-fiberhome_hg5382a.itb").is_file()
    assert (latest_out / f"dros-debs-{latest_label}-arm64.tar.gz").is_file()
    latest_manifest = json.loads(
        (latest_out / "release-manifest.json").read_text(encoding="utf-8")
    )
    assert latest_manifest["is_prerelease"] is True
    assert latest_manifest["debian_version"] == "12.15"


def test_prepare_release_bundle_rejects_missing_and_oversized(tmp_path: Path) -> None:
    images_dir = tmp_path / "partial"
    images_dir.mkdir()
    single = images_dir / "dros-bookworm-6.18-fiberhome_hg5382a.itb"
    single.write_bytes(b"small")

    with pytest.raises(FileNotFoundError, match="Missing expected release FIT image"):
        prepare_release_bundle(
            REPO_ROOT,
            tag="v0.2.0",
            images_dir=images_dir,
            out_dir=tmp_path / "out-missing",
            require_complete_matrix=True,
        )

    partial = prepare_release_bundle(
        REPO_ROOT,
        tag="v0.2.0-rc1",
        images_dir=images_dir,
        out_dir=tmp_path / "out-partial",
        qemu_verified=False,
        require_complete_matrix=False,
    )
    assert len(partial["images"]) == 1
    notes = Path(partial["notes_path"]).read_text(encoding="utf-8")
    assert "SKIPPED" in notes

    # Oversized .itb (> 58 MiB) must be rejected.
    big_dir = tmp_path / "big"
    big_dir.mkdir()
    big_itb = big_dir / "dros-bookworm-6.18-fiberhome_hg5382a.itb"
    with big_itb.open("wb") as fh:
        fh.truncate(58 * MIB + 1)

    with pytest.raises(ValueError, match="exceeds FIT gate"):
        prepare_release_bundle(
            REPO_ROOT,
            tag="v0.2.0",
            images_dir=big_dir,
            out_dir=tmp_path / "out-big",
            require_complete_matrix=False,
        )


def test_release_cli_tag_plan_and_prepare(
    tmp_path: Path, capsys: pytest.CaptureFixture[str]
) -> None:
    rc = cli.main(
        [
            "--repo-root",
            str(REPO_ROOT),
            "release",
            "tag",
            "--version",
            "v0.3.0",
            "--debian-version",
            "12.15",
        ]
    )
    assert rc == 0
    assert capsys.readouterr().out.strip() == "v0.3.0-deb12.15-k6.18.71"

    rc = cli.main(
        [
            "--repo-root",
            str(REPO_ROOT),
            "release",
            "tag",
            "--debian-version",
            "12.15",
        ]
    )
    assert rc == 0
    assert capsys.readouterr().out.strip() == "latest-deb12.15-k6.18.71"

    rc = cli.main(
        [
            "--repo-root",
            str(REPO_ROOT),
            "release",
            "plan",
            "--event",
            "push",
            "--tag",
            "v0.3.0-rc2",
            "--debian-version",
            "12.15",
            "--skip-qemu",
            "--json",
        ]
    )
    assert rc == 0
    plan = json.loads(capsys.readouterr().out)
    assert plan["tag"] == "v0.3.0-rc2-deb12.15-k6.18.71"
    assert plan["version_label"] == "v0.3.0-rc2-deb12.15-k6.18.71"
    assert plan["cleanup_pushed_tag"] == "v0.3.0-rc2"
    assert plan["is_prerelease"] is True
    assert plan["is_draft"] is False
    assert plan["run_qemu"] is True
    assert len(plan["image_jobs"]) == 3

    label = "v0.3.0-deb12.15-k6.18.71"
    images_dir, k_dir, u_dir = _write_fake_matrix_artifacts(
        tmp_path / "cli-in", version_label=label
    )
    out_dir = tmp_path / "cli-out"
    rc = cli.main(
        [
            "--repo-root",
            str(REPO_ROOT),
            "release",
            "prepare",
            "--tag",
            label,
            "--version-label",
            label,
            "--debian-version",
            "12.15",
            "--images-dir",
            str(images_dir),
            "--kernel-deb-dir",
            str(k_dir),
            "--userspace-deb-dir",
            str(u_dir),
            "--out-dir",
            str(out_dir),
            "--commit-sha",
            "deadbeef",
            "--json",
        ]
    )
    assert rc == 0
    prepared = json.loads(capsys.readouterr().out)
    assert prepared["tag"] == label
    assert prepared["version_label"] == label
    assert (out_dir / "SHA256SUMS").is_file()


def test_release_workflow_structure_and_permissions() -> None:
    wf_path = REPO_ROOT / ".github" / "workflows" / "release.yml"
    raw = wf_path.read_text(encoding="utf-8")
    data: dict[str, Any] = yaml.safe_load(raw)

    # PyYAML parses bare `on:` as boolean True.
    triggers = data.get("on") or data.get(True)
    assert isinstance(triggers, dict)
    assert triggers["push"]["tags"] == ["v*"]
    assert "workflow_dispatch" in triggers
    assert triggers["workflow_dispatch"]["inputs"]["publish_mode"]["default"] == "auto"

    assert data["permissions"] == {"contents": "read"}
    jobs = data["jobs"]
    assert set(jobs) == {"prepare", "build-kernel", "build-image", "publish-release"}
    for jname, jdef in jobs.items():
        if jname == "publish-release":
            assert jdef["permissions"] == {"contents": "write"}
        else:
            assert "permissions" not in jdef

    assert "build-image" in jobs["publish-release"]["needs"]
    assert "sha256sum -c SHA256SUMS" in raw
    assert "arch-test arm64" in raw
    assert "gh release delete-asset" in raw
    assert "refs/tags/latest" in raw
    assert '":refs/tags/${CLEANUP_PUSHED_TAG}"' in raw
    for forbidden in ("rustup", "cargo", "g++-aarch64-linux-gnu"):
        assert forbidden not in raw
