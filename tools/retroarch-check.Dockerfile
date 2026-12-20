# SPDX-License-Identifier: Apache-2.0
#
# The frontend for tools/retroarch-check.sh: a pinned RetroArch on a pinned base
# and a dated package snapshot.
FROM ubuntu:resolute@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
ENV DEBIAN_FRONTEND=noninteractive
RUN test -s /usr/share/keyrings/ubuntu-archive-keyring.gpg \
    && rm -rf /etc/apt/sources.list /etc/apt/sources.list.d/* \
    && printf '%s\n' \
        'Types: deb' \
        'URIs: https://snapshot.ubuntu.com/ubuntu/20261214T000000Z/' \
        'Suites: resolute resolute-updates resolute-security' \
        'Components: main universe' \
        'Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg' \
        > /etc/apt/sources.list.d/snapshot.sources
# The base has no CA certificates and the snapshot redirects to HTTPS. Only the
# two commands that fetch them skip the TLS peer check; apt still verifies the
# signed index and the package hashes.
RUN apt-get -o Acquire::https::Verify-Peer=false -o Acquire::Retries=5 update
RUN apt-get -o Acquire::https::Verify-Peer=false -o Acquire::Retries=5 install -y --no-install-recommends ca-certificates
RUN dpkg-query -W -f='${Version}' ca-certificates > /etc/mappyhour-ca-certificates.version \
    && ! grep -rEi 'verify-(peer|host)|allowinsecure|trusted=yes' /etc/apt
RUN apt-get -o Acquire::Retries=5 update \
    && apt-get -o Acquire::Retries=5 install -y --no-install-recommends \
        retroarch=1.22.2+dfsg-2ubuntu1 xvfb xauth libgl1-mesa-dri libgl1 \
        python3 gcc libc6-dev xdotool alsa-utils
