"""Unified command-line interface for Bifrost OS host tooling."""

from __future__ import annotations

import argparse
import json
from dataclasses import asdict
from pathlib import Path

from bifrost_build.fit_image import render_its
from bifrost_build.loader import (
    build_matrix_plan,
    find_repo_root,
    load_all_boards,
    validate_repo,
)
from bifrost_build.sync import build_upstream_status


def _cmd_validate(args: argparse.Namespace) -> int:
    repo_root = find_repo_root(Path(args.repo_root) if args.repo_root else None)
    errors = validate_repo(repo_root)
    if errors:
        for err in errors:
            print(f"ERROR: {err}")
        return 1
    print(f"OK: validated Bifrost repository at {repo_root}")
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
        print(f"Upstream Lock (updated_at={status['updated_at']}):")
        for entry in status["upstreams"]:
            state = "enabled" if entry["enabled"] else "disabled"
            commit = entry["commit"] or "unpinned"
            print(f"  - {entry['name']} [{state}] role={entry['role']} commit={commit}")
        print("Patch Queues:")
        for qpath, layers in status["patch_queues"].items():
            summary = ", ".join(f"{item['layer']}={item['patch_count']}" for item in layers)
            print(f"  - {qpath}: {summary}")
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
    parser = argparse.ArgumentParser(prog="bifrost_build", description="Bifrost OS build CLI")
    parser.add_argument("--repo-root", default=None, help="Path to Bifrost repository root")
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

    p_up = sub.add_parser("upstream", help="Inspect upstream locks and patch queues")
    usub = p_up.add_subparsers(dest="upstream_cmd", required=True)
    p_ustatus = usub.add_parser("status", help="Show locked upstreams and patch counts")
    p_ustatus.add_argument("--json", action="store_true")
    p_ustatus.set_defaults(func=_cmd_upstream_status)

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
