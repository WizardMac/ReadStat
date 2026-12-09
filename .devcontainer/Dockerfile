FROM mcr.microsoft.com/devcontainers/base:bookworm

# Toolchain matching the Linux CI job (.github/workflows/build.yml):
# autotools + gcc/clang, zlib for the zsav support, gdb/valgrind for debugging.
RUN apt-get update \
    && export DEBIAN_FRONTEND=noninteractive \
    && apt-get install -y --no-install-recommends \
        autoconf \
        automake \
        autopoint \
        build-essential \
        clang \
        gdb \
        gettext \
        libtool \
        pkg-config \
        python3 \
        python3-venv \
        valgrind \
        xxd \
        zlib1g-dev \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*

# Python tooling for producing/comparing reference test data (parquet).
RUN python3 -m venv /opt/venv \
    && /opt/venv/bin/pip install --no-cache-dir pandas pyarrow
ENV PATH="/opt/venv/bin:${PATH}"
