# Build image for tools/package-linux.sh: Ubuntu 22.04, amd64, for its older
# glibc. The base is pinned by digest; the script records this line's digest.
FROM ubuntu:jammy@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f
RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        gcc libc6-dev binutils \
    && rm -rf /var/lib/apt/lists/*
