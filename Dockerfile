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
        g++-aarch64-linux-gnu \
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

# Install Rust stable via rustup because openwrt-pon-userspace uses Cargo.lock v4,
# which Ubuntu 24.04's apt cargo (1.75) cannot parse.
ENV RUSTUP_HOME=/opt/rustup \
    CARGO_HOME=/opt/cargo \
    PATH=/opt/cargo/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

RUN curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs \
        | sh -s -- -y --profile minimal --default-toolchain stable \
    && rustup target add aarch64-unknown-linux-gnu \
    && chmod -R a+rX /opt/rustup /opt/cargo

RUN git config --system --add safe.directory '*'

ENV PYTHONPATH=/workspace/tools \
    PYTHONDONTWRITEBYTECODE=1 \
    PYTHONUNBUFFERED=1

COPY docker/entrypoint.sh /usr/local/bin/bifrost-docker-entrypoint
RUN chmod 0755 /usr/local/bin/bifrost-docker-entrypoint

WORKDIR /workspace

ENTRYPOINT ["/usr/local/bin/bifrost-docker-entrypoint"]
CMD ["/bin/bash"]
