#!/bin/sh
set -eu

SCRIPT_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(CDPATH='' cd -- "${SCRIPT_DIR}/.." && pwd)"
IMAGE="${DROS_DOCKER_IMAGE:-dros-builder:latest}"

usage() {
    cat <<'EOF'
Usage: ./tools/docker-build.sh [--rebuild-image] [command [args...]]

Builds or reuses the multi-arch DROS Docker builder image and runs commands
inside it with the repository bind-mounted at /workspace.

Examples:
  ./tools/docker-build.sh build-all
  DROS_BOARDS=fiberhome_hg5382a DROS_SUITES=trixie ./tools/docker-build.sh build-all
  DROS_VERIFY_QEMU=1 ./tools/docker-build.sh build-all
  ./tools/docker-build.sh python3 -m dros_build validate
  ./tools/docker-build.sh python3 -m dros_build build packages --out-dir build/debs/userspace
  ./tools/docker-build.sh --rebuild-image /bin/bash

Environment overrides:
  DROS_DOCKER_IMAGE    Image tag (default: dros-builder:latest)
  DROS_KERNEL_STREAM   Kernel stream for build-all (default: 6.18)
  DROS_SUITES          Space-separated Debian suites (default: "trixie bookworm")
  DROS_BOARDS          Space-separated board IDs
  DROS_VERIFY_QEMU     Set to 1 to run QEMU nandsim verification after each image
  SSH_AUTHORIZED_KEYS     Optional SSH public key(s) injected into admin authorized_keys
EOF
}

rebuild=0
if [ "$#" -gt 0 ]; then
    case "$1" in
        -h | --help)
            usage
            exit 0
            ;;
        --rebuild-image)
            rebuild=1
            shift
            ;;
    esac
fi

if [ "${rebuild}" -eq 1 ]; then
    docker build --pull -t "${IMAGE}" "${REPO_ROOT}"
elif ! docker image inspect "${IMAGE}" >/dev/null 2>&1; then
    docker build -t "${IMAGE}" "${REPO_ROOT}"
fi

mkdir -p \
    "${REPO_ROOT}/build/.cargo-registry" \
    "${REPO_ROOT}/build/.cargo-git" \
    "${REPO_ROOT}/out"

# Prepend IMAGE before user command args, then prepend docker run options so
# positional parameters stay properly quoted with zero word-splitting.
if [ "$#" -eq 0 ]; then
    set -- /bin/bash
fi
set -- "${IMAGE}" "$@"

[ "${DROS_KERNEL_STREAM+set}" = "set" ] && set -- -e DROS_KERNEL_STREAM "$@"
[ "${DROS_SUITES+set}" = "set" ] && set -- -e DROS_SUITES "$@"
[ "${DROS_BOARDS+set}" = "set" ] && set -- -e DROS_BOARDS "$@"
[ "${DROS_VERIFY_QEMU+set}" = "set" ] && set -- -e DROS_VERIFY_QEMU "$@"
[ "${SSH_AUTHORIZED_KEYS+set}" = "set" ] && set -- -e SSH_AUTHORIZED_KEYS "$@"

if [ -t 0 ] && [ -t 1 ]; then
    set -- -it "$@"
fi

exec docker run \
    --rm \
    --privileged \
    -v "${REPO_ROOT}:/workspace" \
    -v "${REPO_ROOT}/build/.cargo-registry:/opt/cargo/registry" \
    -v "${REPO_ROOT}/build/.cargo-git:/opt/cargo/git" \
    -e "HOST_UID=$(id -u)" \
    -e "HOST_GID=$(id -g)" \
    "$@"
