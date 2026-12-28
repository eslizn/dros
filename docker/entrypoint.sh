#!/bin/sh
set -eu

fix_ownership() {
    uid="${HOST_UID:-}"
    gid="${HOST_GID:-}"
    case "${uid}" in
        "" | *[!0-9]*) return 0 ;;
    esac
    case "${gid}" in
        "" | *[!0-9]*) return 0 ;;
    esac
    if [ "${uid}:${gid}" = "0:0" ]; then
        return 0
    fi

    for path in \
        /workspace/out \
        /workspace/build/debs \
        /workspace/build/userspace \
        /workspace/build/kernel/artifacts \
        /workspace/build/.cargo-registry \
        /workspace/build/.cargo-git; do
        if [ -e "${path}" ]; then
            chown -R "${uid}:${gid}" "${path}" 2>/dev/null || true
        fi
    done
}

ensure_qemu_binfmt() {
    if [ "$(uname -m)" = "aarch64" ]; then
        return 0
    fi
    if [ ! -x /usr/bin/qemu-aarch64-static ]; then
        return 0
    fi
    if [ -d /proc/sys/fs/binfmt_misc ] && [ ! -e /proc/sys/fs/binfmt_misc/status ]; then
        mount binfmt_misc -t binfmt_misc /proc/sys/fs/binfmt_misc 2>/dev/null || true
    fi
    if [ ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] && [ -w /proc/sys/fs/binfmt_misc/register ]; then
        dpkg-reconfigure -f noninteractive qemu-user-static >/dev/null 2>&1 || \
            /usr/libexec/qemu-binfmt-conf.sh --qemu-path /usr/bin --qemu-suffix -static --persistent yes >/dev/null 2>&1 || \
            true
    fi
}

trap fix_ownership EXIT

ensure_qemu_binfmt

if [ "$#" -eq 0 ]; then
    set -- /bin/bash
fi

if [ "$1" = "build-all" ]; then
    shift
    kernel_stream="${BIFROST_KERNEL_STREAM:-6.18}"
    suites="${BIFROST_SUITES:-trixie bookworm}"
    boards="${BIFROST_BOARDS:-fiberhome_hg5382a fiberhome_hg5585f-ct fiberhome_hg5585f-cu}"

    python3 -m bifrost_build validate
    python3 -m bifrost_build upstream fetch
    python3 -m bifrost_build build kernel --kernel-stream "${kernel_stream}"
    python3 -m bifrost_build build packages --out-dir build/debs/userspace

    for suite in ${suites}; do
        for board in ${boards}; do
            python3 -m bifrost_build build image \
                --no-sudo \
                --board "${board}" \
                --suite "${suite}" \
                --kernel-stream "${kernel_stream}"
            if [ "${BIFROST_VERIFY_QEMU:-0}" = "1" ]; then
                python3 -m bifrost_build verify qemu \
                    --image "out/bifrost-${suite}-${kernel_stream}-${board}.itb" \
                    --kernel build/kernel/artifacts/Image
            fi
        done
    done
    exit 0
fi

# Run command as a child process (not exec) so the EXIT trap restores host UID:GID.
"$@"
