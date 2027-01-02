"""Unified command-line interface for DROS host tooling."""

from __future__ import annotations

import argparse
import json
from dataclasses import asdict
from pathlib import Path
from typing import Any

from dros_build.fit_image import MIB, render_its
from dros_build.kernel import (
    DEFAULT_ARCH,
    DEFAULT_CROSS_COMPILE,
    build_all_kernel_artifacts,
)
from dros_build.loader import (
    VALID_KERNEL_CHANNELS,
    build_matrix_plan,
    find_repo_root,
    load_all_boards,
    stream_patch_dir,
    validate_repo,
)
from dros_build.packages_deb import build_userspace_packages
from dros_build.qemu_verify import run_qemu_acceptance
from dros_build.release import (
    VALID_PUBLISH_MODES,
    filter_matrix_plan,
    prepare_release_bundle,
    resolve_release_policy,
    resolve_release_version,
    resolve_upstream_versions,
)
from dros_build.rootfs import build_board_image
from dros_build.sync import (
    build_upstream_status,
    check_upstream_updates,
    configure_kernel_tracking,
    fetch_upstreams,
    sync_openwrt_patches_and_dts,
    verify_patch_queue_clean,
)


def _json_default(obj: Any) -> Any:
    if isinstance(obj, Path):
        return str(obj)
    raise TypeError(f"Object of type {type(obj).__name__} is not JSON serializable")


def _cmd_validate(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    errors = validate_repo(repo_root)
    if errors:
        for err in errors:
            print(f"ERROR: {err}")
        return 1
    print(f"OK: validated DROS repository at {repo_root}")
    return 0


def _cmd_board_list(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    boards = load_all_boards(repo_root)
    for board in sorted(boards.values(), key=lambda b: b.id):
        print(
            f"{board.id}\t{board.target_family}/{board.target_subtarget}\t"
            f"loadaddr={board.kernel_loadaddr}\tdtb={board.dtb}"
        )
    return 0


def _cmd_board_show(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    boards = load_all_boards(repo_root)
    if args.board_id not in boards:
        print(f"ERROR: unknown board '{args.board_id}'")
        return 1
    board = boards[args.board_id]
    data = asdict(board)
    data["source_path"] = board.source_path.relative_to(repo_root).as_posix()
    data["rootfs_dirs"] = [p.relative_to(repo_root).as_posix() for p in board.rootfs_dirs]
    if args.json:
        print(json.dumps(data, indent=2, ensure_ascii=False))
    else:
        print(f"Board:        {board.id} ({board.vendor} {board.model} {board.variant})")
        print(f"Target:       {board.target_family}/{board.target_subtarget} ({board.arch})")
        print(f"LoadAddr:     {board.kernel_loadaddr}")
        print(f"DTB:          {board.dtb}")
        print(
            f"FIT Gate:     <= {board.max_fit_size_mib} MiB "
            f"(raw kernel <= {board.max_uncompressed_kernel_mib} MiB)"
        )
        print(f"Capabilities: {', '.join(board.capabilities)}")
        print(f"Packages:     {', '.join(board.packages)}")
    return 0


def _cmd_matrix_list(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    plan = build_matrix_plan(repo_root)
    if args.json:
        print(json.dumps(plan, indent=2))
    else:
        print(f"Kernel jobs ({len(plan['kernel_jobs'])}):")
        for job in plan["kernel_jobs"]:
            print(f"  - {job['target']} @ {job['kernel_stream']} ({job['upstream']})")
        print(f"Image jobs ({len(plan['image_jobs'])}):")
        for job in plan["image_jobs"]:
            print(
                f"  - {job['board']} | {job['suite']} | kernel={job['kernel_stream']} "
                f"| loadaddr={job['kernel_loadaddr']}"
            )
    return 0


def _cmd_upstream_status(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    status = build_upstream_status(repo_root)
    if args.json:
        print(json.dumps(status, indent=2))
    else:
        policy = status.get("tracking_policy") or {}
        print(
            f"Tracking Policy: channel={policy.get('kernel_channel', 'latest-lts')} "
            f"min_series={policy.get('min_kernel_series')} "
            f"target_stream={policy.get('target_stream')} "
            f"target_version={policy.get('target_version')}"
        )
        print(f"Upstream Lock (updated_at={status['updated_at']}):")
        for entry in status["upstreams"]:
            state = "enabled" if entry["enabled"] else "disabled"
            extras = []
            if entry.get("channel"):
                extras.append(f"channel={entry['channel']}")
            if entry.get("version"):
                extras.append(f"version={entry['version']}")
            extras.append(f"commit={entry['commit'] or 'unpinned'}")
            print(f"  - {entry['name']} [{state}] role={entry['role']} {' '.join(extras)}")
        print("Patch Queues:")
        for qpath, layers in status["patch_queues"].items():
            summary = ", ".join(f"{item['layer']}={item['patch_count']}" for item in layers)
            print(f"  - {qpath}: {summary}")
    return 0


def _cmd_upstream_check(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = check_upstream_updates(
        repo_root,
        channel=args.channel,
        target_stream=args.stream,
        target_version=args.version,
        min_series=args.min_series,
        check_git_remotes=not args.no_git_remotes,
    )
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        pol = result["policy"]
        sel = result["selected_kernel"]
        print(
            f"Policy: channel={pol['kernel_channel']} "
            f"min_series={pol['min_kernel_series']} "
            f"target_stream={pol['target_stream']} "
            f"target_version={pol['target_version']}"
        )
        print(
            f"Selected kernel: {sel['version']} (series={sel['series']}, moniker={sel['moniker']})"
        )
        if sel["ignored_newer_non_lts"]:
            ignored = ", ".join(
                f"{item['version']}({item['moniker']})" for item in sel["ignored_newer_non_lts"]
            )
            print(f"Ignored newer non-selected releases: {ignored}")
        for kcheck in result["kernel_upstreams"]:
            flag = "UPDATE" if kcheck["update_available"] else "UP-TO-DATE"
            print(
                f"  - {kcheck['name']}: locked={kcheck['locked_version']} "
                f"target={kcheck['selected_version']} [{flag}]"
            )
        for gcheck in result["git_upstreams"]:
            print(
                f"  - {gcheck['name']} ({gcheck['branch']}): "
                f"locked={gcheck['locked_commit']} remote={gcheck['remote_commit']} "
                f"[{gcheck['status']}]"
            )
    return 0


def _cmd_upstream_configure(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = configure_kernel_tracking(
        repo_root,
        channel=args.channel,
        target_stream=args.stream,
        clear_stream=args.clear_stream,
        target_version=args.version,
        clear_version=args.clear_version,
        min_series=args.min_series,
        sync_lock=args.sync_lock,
        upstream_name=args.upstream,
    )
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        pol = result["tracking_policy"]
        print(
            f"Updated tracking_policy: channel={pol.get('kernel_channel')} "
            f"min_series={pol.get('min_kernel_series')} "
            f"target_stream={pol.get('target_stream')} "
            f"target_version={pol.get('target_version')}"
        )
        if result.get("synced_kernel"):
            sk = result["synced_kernel"]
            print(
                f"Synced lock entry '{result['upstream']}': "
                f"{sk['version']} (moniker={sk['moniker']}, sha256={sk['sha256']})"
            )
    return 0


def _cmd_upstream_fetch(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    fetched = fetch_upstreams(
        repo_root,
        cache_dir=Path(args.cache_dir) if args.cache_dir else None,
        include_firmware=not args.no_firmware,
    )
    if args.json:
        print(json.dumps(fetched, indent=2, default=_json_default))
    else:
        for name, path in fetched.items():
            print(f"{name}\t{path}")
    return 0


def _cmd_upstream_sync_openwrt(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = sync_openwrt_patches_and_dts(
        repo_root,
        openwrt_dir=Path(args.openwrt_dir) if args.openwrt_dir else None,
        kernel_stream=args.kernel_stream,
        verify_tree=Path(args.verify_tree) if args.verify_tree else None,
    )
    if args.json:
        print(json.dumps(result, indent=2, default=_json_default))
    else:
        print(
            f"Synced DTS ({result['dts_count']} files, "
            f"{len(result.get('preserved_dts_files', []))} internalized preserved) "
            f"from openwrt/openwrt @ {result['openwrt_commit']}"
        )
        if result.get("patches_synced"):
            summary = ", ".join(
                f"{item['layer']}={item['patch_count']}" for item in result.get("layers", [])
            )
            print(f"Patches: {summary}")
    return 0


def _cmd_upstream_verify_patches(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    kernel_tree = (
        Path(args.kernel_tree)
        if args.kernel_tree
        else (repo_root / "build" / "sources" / "patch-verify-tree")
    )
    patch_dir = stream_patch_dir(repo_root, args.target, args.kernel_stream)
    results = verify_patch_queue_clean(kernel_tree, patch_dir, base_ref=args.base_ref)
    if args.json:
        print(json.dumps(results, indent=2))
    else:
        print(f"OK: verified {len(results)} patches cleanly (zero fuzz, zero offset)")
    return 0


def _cmd_build_kernel(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = build_all_kernel_artifacts(
        repo_root,
        kernel_version=args.kernel_version,
        target=args.target,
        kernel_stream=args.kernel_stream,
        arch=args.arch,
        cross_compile=args.cross_compile,
        jobs=args.jobs,
        force=args.force,
    )
    if args.json:
        print(json.dumps(result, indent=2, default=_json_default))
    else:
        kinfo = result["kernel"]
        print(
            f"OK: built {kinfo['kernel_release']} "
            f"(Image={kinfo['image_bytes']} B / {kinfo['image_bytes'] / MIB:.2f} MiB, "
            f"Image.gz={kinfo['image_gz_bytes']} B)"
        )
        print(f"  linux-image: {result['linux_image_deb']}")
        print(f"  pon-modules: {result['pon_modules']['deb']}")
        print(f"  mt76-modules: {result['mt76_modules']['deb']}")
        for pkg, info in result["npu_firmware"].items():
            print(f"  {pkg}: {info['deb']}")
    return 0


def _cmd_build_packages(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    debs = build_userspace_packages(
        repo_root,
        out_dir=Path(args.out_dir) if args.out_dir else None,
    )
    if args.json:
        print(json.dumps([str(p) for p in debs], indent=2))
    else:
        for deb in debs:
            print(deb)
    return 0


def _cmd_build_image(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = build_board_image(
        repo_root,
        args.board,
        args.suite,
        kernel_stream=args.kernel_stream,
        kernel_artifacts_dir=(
            Path(args.kernel_artifacts_dir) if args.kernel_artifacts_dir else None
        ),
        kernel_deb_dir=Path(args.kernel_deb_dir) if args.kernel_deb_dir else None,
        userspace_deb_dir=Path(args.userspace_deb_dir) if args.userspace_deb_dir else None,
        out_dir=Path(args.out_dir) if args.out_dir else None,
        image_id=args.image_id,
        ssh_authorized_keys=args.ssh_authorized_keys,
        output_name=args.output_name,
        use_sudo=not args.no_sudo,
    )
    if args.json:
        print(json.dumps(asdict(result), indent=2, default=_json_default))
    else:
        fit = result.fit_result
        print(
            f"OK: {result.output_itb} "
            f"({fit.fit_bytes} B / {fit.fit_bytes / MIB:.2f} MiB, "
            f"rootfs@{fit.rootfs_offset}+{fit.rootfs_size}, image_id={result.image_id})"
        )
    return 0


def _cmd_verify_qemu(args: argparse.Namespace) -> int:
    result = run_qemu_acceptance(
        Path(args.image),
        kernel_image=Path(args.kernel) if args.kernel else None,
        initramfs_path=Path(args.initramfs) if args.initramfs else None,
        test_upgrade=not args.no_upgrade_test,
        timeout_sec=args.timeout,
        work_dir=Path(args.work_dir) if args.work_dir else None,
    )
    if args.json:
        print(json.dumps(result, indent=2, default=_json_default))
    else:
        print(f"OK: QEMU acceptance passed for {result['image']}")
        for key, val in result["checks"].items():
            print(f"  {key}: {val}")
        print(f"  log: {result['log_path']}")
    return 0


def _cmd_release_tag(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    upstream_vers = resolve_upstream_versions(
        repo_root,
        suite=args.suite,
        kernel_stream=args.kernel_stream,
        debian_version=args.debian_version,
    )
    ver_info = resolve_release_version(
        args.version,
        event_name="workflow_dispatch",
        debian_version=upstream_vers["debian_version"],
        kernel_version=upstream_vers["kernel_version"],
    )
    if args.json:
        print(json.dumps(ver_info, indent=2, default=_json_default))
    else:
        print(ver_info["version_label"])
    return 0


def _cmd_release_plan(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    filtered = filter_matrix_plan(
        build_matrix_plan(repo_root),
        boards_csv="" if args.event == "push" else args.boards,
        suites_csv="" if args.event == "push" else args.suites,
    )
    eff_suite = str(filtered["image_jobs"][0]["suite"])
    eff_stream = args.kernel_stream or str(filtered["image_jobs"][0]["kernel_stream"])
    upstream_vers = resolve_upstream_versions(
        repo_root,
        suite=eff_suite,
        kernel_stream=eff_stream,
        debian_version=args.debian_version,
    )
    policy = resolve_release_policy(
        event_name=args.event,
        tag=args.tag,
        publish_mode=args.publish_mode,
        skip_qemu=args.skip_qemu,
        debian_version=upstream_vers["debian_version"],
        kernel_version=upstream_vers["kernel_version"],
    )
    payload = {**policy, **filtered}
    if args.json:
        print(json.dumps(payload, indent=2, default=_json_default))
    else:
        print(
            f"Release plan: tag={payload['tag']} label={payload['version_label']} "
            f"mode={payload['publish_mode']} publish={payload['should_publish']} "
            f"draft={payload['is_draft']} prerelease={payload['is_prerelease']} "
            f"qemu={payload['run_qemu']} kernels={len(payload['kernel_jobs'])} "
            f"images={len(payload['image_jobs'])}"
        )
    return 0


def _cmd_release_prepare(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    result = prepare_release_bundle(
        repo_root,
        tag=args.tag,
        images_dir=Path(args.images_dir),
        version_label=args.version_label,
        debian_version=args.debian_version,
        kernel_deb_dir=Path(args.kernel_deb_dir) if args.kernel_deb_dir else None,
        userspace_deb_dir=Path(args.userspace_deb_dir) if args.userspace_deb_dir else None,
        out_dir=Path(args.out_dir),
        commit_sha=args.commit_sha,
        qemu_verified=not args.no_qemu_verified,
        boards_csv=args.boards,
        suites_csv=args.suites,
        require_complete_matrix=not args.allow_partial,
    )
    if args.json:
        print(json.dumps(result, indent=2, default=_json_default))
    else:
        print(
            f"OK: prepared release bundle for {result['version_label']} "
            f"(tag={result['tag']}) at {result['out_dir']}"
        )
        print(f"  images: {len(result['images'])}")
        if result["debs_archive"]:
            print(f"  debs: {result['debs_archive']['filename']}")
        print(f"  checksums: {result['sha256sums_path']}")
        print(f"  notes: {result['notes_path']}")
    return 0


def _cmd_fit_render(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    boards = load_all_boards(repo_root)
    if args.board not in boards:
        print(f"ERROR: unknown board '{args.board}'")
        return 1
    its_text = render_its(
        boards[args.board],
        kernel_path=args.kernel,
        dtb_path=args.dtb,
        initramfs_path=args.initramfs,
        rootfs_path=args.rootfs,
    )
    if args.output:
        Path(args.output).write_text(its_text, encoding="utf-8")
    else:
        print(its_text, end="")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="dros_build", description="DROS build CLI")
    parser.add_argument("--repo-root", default=None, help="Path to DROS repository root")
    sub = parser.add_subparsers(dest="command", required=True)

    p_val = sub.add_parser("validate", help="Validate repository configuration and constraints")
    p_val.set_defaults(func=_cmd_validate)

    p_board = sub.add_parser("board", help="Inspect board definitions")
    bsub = p_board.add_subparsers(dest="board_cmd", required=True)
    p_blist = bsub.add_parser("list", help="List all boards")
    p_blist.set_defaults(func=_cmd_board_list)
    p_bshow = bsub.add_parser("show", help="Show resolved board configuration")
    p_bshow.add_argument("board_id")
    p_bshow.add_argument("--json", action="store_true")
    p_bshow.set_defaults(func=_cmd_board_show)

    p_mat = sub.add_parser("matrix", help="Inspect 2D build matrix")
    msub = p_mat.add_subparsers(dest="matrix_cmd", required=True)
    p_mlist = msub.add_parser("list", help="Emit deduplicated kernel and image jobs")
    p_mlist.add_argument("--json", action="store_true")
    p_mlist.set_defaults(func=_cmd_matrix_list)

    p_up = sub.add_parser("upstream", help="Manage upstream locks, sync, and patch queues")
    usub = p_up.add_subparsers(dest="upstream_cmd", required=True)
    p_ustatus = usub.add_parser("status", help="Show locked upstreams and patch counts")
    p_ustatus.add_argument("--json", action="store_true")
    p_ustatus.set_defaults(func=_cmd_upstream_status)
    p_ucheck = usub.add_parser(
        "check",
        help="Check kernel.org releases.json under tracking_policy (latest-lts by default)",
    )
    p_ucheck.add_argument("--channel", choices=VALID_KERNEL_CHANNELS, default=None)
    p_ucheck.add_argument("--stream", default=None)
    p_ucheck.add_argument("--version", default=None)
    p_ucheck.add_argument("--min-series", default=None)
    p_ucheck.add_argument("--no-git-remotes", action="store_true")
    p_ucheck.add_argument("--json", action="store_true")
    p_ucheck.set_defaults(func=_cmd_upstream_check)
    p_uconf = usub.add_parser(
        "configure",
        help="Adjust kernel tracking_policy in upstreams.lock.yaml (optionally syncing lock)",
    )
    p_uconf.add_argument("--channel", choices=VALID_KERNEL_CHANNELS, default=None)
    p_uconf.add_argument("--stream", default=None)
    p_uconf.add_argument("--clear-stream", action="store_true")
    p_uconf.add_argument("--version", default=None)
    p_uconf.add_argument("--clear-version", action="store_true")
    p_uconf.add_argument("--min-series", default=None)
    p_uconf.add_argument("--upstream", default="linux-6.18")
    p_uconf.add_argument("--sync-lock", action="store_true")
    p_uconf.add_argument("--json", action="store_true")
    p_uconf.set_defaults(func=_cmd_upstream_configure)
    p_ufetch = usub.add_parser("fetch", help="Fetch locked upstream sources and firmware")
    p_ufetch.add_argument("--cache-dir", default=None)
    p_ufetch.add_argument("--no-firmware", action="store_true")
    p_ufetch.add_argument("--json", action="store_true")
    p_ufetch.set_defaults(func=_cmd_upstream_fetch)
    p_usync = usub.add_parser(
        "sync-openwrt",
        help="Sync AN7581 DTS and 3-layer patch queue from openwrt/openwrt",
    )
    p_usync.add_argument("--openwrt-dir", default=None)
    p_usync.add_argument("--kernel-stream", default="6.18")
    p_usync.add_argument("--verify-tree", default=None)
    p_usync.add_argument("--json", action="store_true")
    p_usync.set_defaults(func=_cmd_upstream_sync_openwrt)
    p_uver = usub.add_parser(
        "verify-patches", help="Verify 3-layer patch queue applies with zero fuzz/offset"
    )
    p_uver.add_argument("--kernel-tree", default=None)
    p_uver.add_argument("--target", default="airoha/an7581")
    p_uver.add_argument("--kernel-stream", default="6.18")
    p_uver.add_argument("--base-ref", default=None)
    p_uver.add_argument("--json", action="store_true")
    p_uver.set_defaults(func=_cmd_upstream_verify_patches)

    p_build = sub.add_parser("build", help="Build kernel, packages, and FIT images")
    bld_sub = p_build.add_subparsers(dest="build_cmd", required=True)
    p_bk = bld_sub.add_parser("kernel", help="Build kernel, DTBs, OOT modules, and NPU firmware")
    p_bk.add_argument(
        "--kernel-version",
        default=None,
        help="Override locked kernel version from upstreams.lock.yaml",
    )
    p_bk.add_argument("--kernel-stream", default="6.18")
    p_bk.add_argument("--target", help="Enabled family/subtarget to compile")
    p_bk.add_argument("--arch", default=DEFAULT_ARCH)
    p_bk.add_argument("--cross-compile", default=DEFAULT_CROSS_COMPILE)
    p_bk.add_argument("--jobs", type=int, default=None)
    p_bk.add_argument("--force", action="store_true")
    p_bk.add_argument("--json", action="store_true")
    p_bk.set_defaults(func=_cmd_build_kernel)

    p_bp = bld_sub.add_parser("packages", help="Build DROS userspace .deb packages")
    p_bp.add_argument("--out-dir", default=None)
    p_bp.add_argument("--json", action="store_true")
    p_bp.set_defaults(func=_cmd_build_packages)

    p_bi = bld_sub.add_parser("image", help="Build per-board Debian rootfs and FIT .itb")
    p_bi.add_argument("--board", required=True)
    p_bi.add_argument("--suite", required=True)
    p_bi.add_argument("--kernel-stream", default="6.18")
    p_bi.add_argument("--kernel-artifacts-dir", default=None)
    p_bi.add_argument("--kernel-deb-dir", default=None)
    p_bi.add_argument("--userspace-deb-dir", default=None)
    p_bi.add_argument("--out-dir", default=None)
    p_bi.add_argument("--image-id", default=None)
    p_bi.add_argument("--ssh-authorized-keys", default=None)
    p_bi.add_argument("--output-name", default=None)
    p_bi.add_argument("--no-sudo", action="store_true")
    p_bi.add_argument("--json", action="store_true")
    p_bi.set_defaults(func=_cmd_build_image)

    p_ver = sub.add_parser("verify", help="Runtime and acceptance verification helpers")
    vsub = p_ver.add_subparsers(dest="verify_cmd", required=True)
    p_vqemu = vsub.add_parser(
        "qemu", help="Boot a FIT .itb in qemu-system-aarch64 via nandsim and verify contracts"
    )
    p_vqemu.add_argument("--image", required=True)
    p_vqemu.add_argument("--kernel", default=None)
    p_vqemu.add_argument("--initramfs", default=None)
    p_vqemu.add_argument("--no-upgrade-test", action="store_true")
    p_vqemu.add_argument("--timeout", type=int, default=240)
    p_vqemu.add_argument("--work-dir", default=None)
    p_vqemu.add_argument("--json", action="store_true")
    p_vqemu.set_defaults(func=_cmd_verify_qemu)

    p_rel = sub.add_parser("release", help="Plan and assemble GitHub Release bundles")
    rsub = p_rel.add_subparsers(dest="release_cmd", required=True)
    p_rtag = rsub.add_parser(
        "tag", help="Resolve composite release version label with upstream versions"
    )
    p_rtag.add_argument(
        "--version",
        default="",
        help="DROS version (e.g. v0.1.0, 0.1.0-rc1, or empty for rolling latest)",
    )
    p_rtag.add_argument("--debian-version", default=None)
    p_rtag.add_argument("--kernel-stream", default="6.18")
    p_rtag.add_argument("--suite", default="bookworm")
    p_rtag.add_argument("--json", action="store_true")
    p_rtag.set_defaults(func=_cmd_release_tag)

    p_rplan = rsub.add_parser(
        "plan", help="Resolve release policy and filtered build matrix for CI"
    )
    p_rplan.add_argument("--event", choices=("push", "workflow_dispatch"), required=True)
    p_rplan.add_argument("--tag", default="")
    p_rplan.add_argument("--publish-mode", choices=VALID_PUBLISH_MODES, default="auto")
    p_rplan.add_argument("--debian-version", default=None)
    p_rplan.add_argument("--kernel-stream", default=None)
    p_rplan.add_argument("--boards", default="")
    p_rplan.add_argument("--suites", default="")
    p_rplan.add_argument("--skip-qemu", action="store_true")
    p_rplan.add_argument("--json", action="store_true")
    p_rplan.set_defaults(func=_cmd_release_plan)

    p_rprep = rsub.add_parser(
        "prepare",
        help="Assemble FIT images, reproducible .deb tarball, manifest, SHA256SUMS, and notes",
    )
    p_rprep.add_argument("--tag", required=True)
    p_rprep.add_argument("--version-label", default=None)
    p_rprep.add_argument("--debian-version", default=None)
    p_rprep.add_argument("--images-dir", required=True)
    p_rprep.add_argument("--kernel-deb-dir", default=None)
    p_rprep.add_argument("--userspace-deb-dir", default=None)
    p_rprep.add_argument("--out-dir", required=True)
    p_rprep.add_argument("--commit-sha", default=None)
    p_rprep.add_argument("--no-qemu-verified", action="store_true")
    p_rprep.add_argument("--boards", default="")
    p_rprep.add_argument("--suites", default="")
    p_rprep.add_argument("--allow-partial", action="store_true")
    p_rprep.add_argument("--json", action="store_true")
    p_rprep.set_defaults(func=_cmd_release_prepare)

    p_fit = sub.add_parser("fit", help="FIT image utilities")
    fsub = p_fit.add_subparsers(dest="fit_cmd", required=True)
    p_its = fsub.add_parser("render-its", help="Render external-data .its for a board")
    p_its.add_argument("--board", required=True)
    p_its.add_argument("--kernel", default="Image.gz")
    p_its.add_argument("--dtb", default=None)
    p_its.add_argument("--initramfs", default="initramfs.cpio.xz")
    p_its.add_argument("--rootfs", default="rootfs.squashfs")
    p_its.add_argument("--output", default=None)
    p_its.set_defaults(func=_cmd_fit_render)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))
