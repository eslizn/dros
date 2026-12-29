FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive \
    TZ=UTC \
    LANG=C.UTF-8 \
    LC_ALL=C.UTF-8

RUN set -eu; \
    dpkg_arch="$(dpkg --print-architecture)"; \
    arch_pkgs=""; \
    case "${dpkg_arch}" in \
        amd64) arch_pkgs="libc6-dev-arm64-cross qemu-user-static binfmt-support arch-test" ;; \
        arm64) arch_pkgs="libc6-dev" ;; \
        *) echo "Unsupported builder host architecture: ${dpkg_arch}" >&2; exit 1 ;; \
    esac; \
    apt-get update; \
    apt-get install -y --no-install-recommends \
        bc \
        binutils-aarch64-linux-gnu \
        bison \
        build-essential \
        ca-certificates \
        cpio \
        curl \
        debootstrap \
        debian-archive-keyring \
        device-tree-compiler \
        dpkg-dev \
        dwarves \
        fakeroot \
        file \
        flex \
        gcc-aarch64-linux-gnu \
        git \
        gzip \
        jq \
        kmod \
        libelf-dev \
        libssl-dev \
        mmdebstrap \
        mtd-utils \
        patch \
        pkg-config \
        python3 \
        python3-pip \
        python3-venv \
        qemu-system-arm \
        rsync \
        shellcheck \
        squashfs-tools \
        sudo \
        u-boot-tools \
        xz-utils \
        zstd \
        ${arch_pkgs}; \
    rm -rf /var/lib/apt/lists/*

RUN python3 -m pip install --no-cache-dir --break-system-packages \
        "PyYAML>=6.0" pytest ruff

RUN git config --system --add safe.directory '*'

ENV PYTHONPATH=/workspace/tools \
    PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1

COPY docker/entrypoint.sh /usr/local/bin/dros-docker-entrypoint
RUN chmod 0755 /usr/local/bin/dros-docker-entrypoint

WORKDIR /workspace

ENTRYPOINT ["/usr/local/bin/dros-docker-entrypoint"]
CMD ["/bin/bash"]
