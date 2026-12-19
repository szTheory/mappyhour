# SPDX-License-Identifier: Apache-2.0
# The machine's source files, listed once. Sourced by the build scripts.
# shellcheck disable=SC2034
CORE_SOURCES='src/ack.c src/cpu.c src/machine.c src/sound.c src/video.c'

# The package's payload, in archive order. SHA256SUMS covers all the others.
# shellcheck disable=SC2034
PACKAGE_PAYLOAD='BUILD-INFO.txt
LICENSE
README.txt
THIRD-PARTY-NOTICES.txt
content/diag.mhd
cores/mappyhour_libretro.so
cores/mappyhour-quit.cfg
es-de/es_systems.xml
info/mappyhour_libretro.info'
# The archive's members, in archive order: the payload, then its checksums.
# shellcheck disable=SC2034
PACKAGE_CONTENTS="$PACKAGE_PAYLOAD
SHA256SUMS"
