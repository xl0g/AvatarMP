# Ubuntu 24.04 / GCC 13: the toolchain the Linux Framework SDK archive is built with.
FROM docker.io/library/ubuntu:24.04
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake ninja-build git curl zip unzip tar pkg-config ca-certificates \
    autoconf autoconf-archive automake libtool python3 linux-libc-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /workspace
