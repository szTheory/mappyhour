# Build image for tools/package-linux.sh: Ubuntu 22.04, amd64, for its older
# glibc. The base is pinned by digest; the script records this line's digest.
FROM ubuntu:jammy@sha256:b000e69a50ff940390233025e7a337fb8469b509e2334fa4d018ac30f3e18cdb
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        gcc libc6-dev binutils \
    && rm -rf /var/lib/apt/lists/*
