#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# usage: package-linux-build.sh revision base-digest
#
# Runs inside the build container of tools/package-linux.sh, from an extracted
# copy of the revision. Writes the archive and its .sha256 to /out.
set -eu
export LC_ALL=C
umask 022

[ "$#" -eq 2 ] || { printf '%s\n' "usage: $0 revision base-digest" >&2; exit 2; }
revision=$1
base=$2
source_dir=$(cd "$(dirname "$0")/.." && pwd)
. "$source_dir/tools/sources.sh"
out=/out
# The highest glibc symbol version of the reviewed module. A different
# measurement needs a review before this changes.
glibc_expected=GLIBC_2.14
module_flags='-std=c11 -O2 -g0 -fPIC -shared -fvisibility=hidden -Wall -Wextra -Wpedantic -Wconversion -Werror -Wl,--no-undefined -Wl,--build-id=none -isystem third_party/libretro -Isrc'
recorded_flags="$module_flags -ffile-prefix-map=<source>=.; strip --strip-unneeded"

fail()
{
    printf 'package: %s\n' "$1" >&2
    exit 1
}

version=$(sed -n 's/^display_version = "\([0-9A-Za-z._-]*\)"$/\1/p' \
    "$source_dir/src/mappyhour_libretro.info")
[ -n "$version" ] || fail 'no display_version'
name=mappyhour-$version-linux-x86_64
archive=$name.tar.gz

# The archive's contents, in archive order. SHA256SUMS covers all the others.
payload='BUILD-INFO.txt
LICENSE
README.txt
THIRD-PARTY-NOTICES.txt
content/diag.mhd
cores/mappyhour_libretro.so
cores/mappyhour-quit.cfg
es-de/es_systems.xml
info/mappyhour_libretro.info'
contents="$payload
SHA256SUMS"

work=$(mktemp -d /tmp/package.XXXXXX)
trap 'rm -rf -- "$work"' EXIT
trap 'exit 1' HUP INT TERM

compiler=$(gcc --version | sed -n 1p)

check_module()
{
    module=$1
    glibc_max=$(objdump -T "$module" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -n 1)
    if [ "$glibc_max" != "$glibc_expected" ]; then
        objdump -T "$module" | grep 'GLIBC_' >&2
        fail "glibc gate: measured $glibc_max, expected $glibc_expected"
    fi
    needed=$(objdump -p "$module" | awk '$1 == "NEEDED" { print $2 }')
    [ "$needed" = libc.so.6 ] || fail "NEEDED gate: $needed"
    nm -D --defined-only "$module" | awk '{ print $NF }' >"$work/symbols"
    [ "$(wc -l <"$work/symbols")" -eq 25 ] &&
        [ "$(grep -c '^retro_' "$work/symbols")" -eq 25 ] ||
        fail "export gate: $(tr '\n' ' ' <"$work/symbols")"
}

# Copies the source to $1/source, builds it and leaves the archive in $1.
build()
{
    tree=$1
    mkdir -p "$tree/source"
    cp -R "$source_dir/." "$tree/source"
    cd "$tree/source"

    gcc -std=c11 -O2 -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc \
        tests/fixture.c -o "$tree/fixture"
    "$tree/fixture" diag >"$tree/diag.mhd"
    # shellcheck disable=SC2086
    gcc $module_flags -ffile-prefix-map="$PWD"=. \
        src/libretro.c $CORE_SOURCES \
        -o "$tree/mappyhour_libretro.so"
    strip --strip-unneeded "$tree/mappyhour_libretro.so"
    check_module "$tree/mappyhour_libretro.so"

    top=$tree/stage/$name
    install -d -m 0755 "$top" "$top/content" "$top/cores" "$top/es-de" \
        "$top/info"
    install -m 0755 "$tree/mappyhour_libretro.so" "$top/cores/"
    install -m 0644 packaging/mappyhour-quit.cfg "$top/cores/"
    install -m 0644 "$tree/diag.mhd" "$top/content/"
    install -m 0644 src/mappyhour_libretro.info "$top/info/"
    install -m 0644 packaging/es_systems.xml "$top/es-de/"
    install -m 0644 LICENSE packaging/README.txt \
        packaging/THIRD-PARTY-NOTICES.txt "$top/"
    printf '%s: %s\n' \
        version "$version" \
        revision "$revision" \
        compiler "$compiler" \
        base "$base" \
        glibc-max "$glibc_max" \
        flags "$recorded_flags" >"$top/BUILD-INFO.txt"
    chmod 0644 "$top/BUILD-INFO.txt"
    (
        cd "$top"
        # shellcheck disable=SC2086
        sha256sum $payload >SHA256SUMS
        chmod 0644 SHA256SUMS
    )

    for file in $contents; do
        printf '%s/%s\n' "$name" "$file"
    done >"$tree/list"
    tar --mtime=@0 --owner=0 --group=0 --numeric-owner --format=ustar \
        -C "$tree/stage" -cf "$tree/archive.tar" -T "$tree/list"
    gzip -n -9 -c "$tree/archive.tar" >"$tree/$archive"
}

# Two builds from different directories must give the same bytes.
build "$work/first"
build "$work/second/elsewhere"
cmp "$work/first/mappyhour_libretro.so" \
    "$work/second/elsewhere/mappyhour_libretro.so" || fail 'the modules differ'
cmp "$work/first/$archive" "$work/second/elsewhere/$archive" ||
    fail 'the archives differ'

cp "$work/first/$archive" "$out/$archive"
(cd "$out" && sha256sum "$archive" >"$archive.sha256")

# The installed check uses only what the finished archive holds, plus the test
# host and test-only images built from the same revision.
(cd "$out" && sha256sum -c "$archive.sha256")
mkdir "$work/installed" "$work/test"
tar -xzf "$out/$archive" -C "$work/installed"
installed=$work/installed/$name
(cd "$installed" && sha256sum -c SHA256SUMS)
for file in $contents; do
    printf './%s\n' "$file"
done | sort >"$work/expected"
(cd "$installed" && find . ! -type d | sort) >"$work/found"
diff "$work/expected" "$work/found" || fail 'the extracted files differ from the list'
strings "$installed/cores/mappyhour_libretro.so" \
    "$installed/BUILD-INFO.txt" >"$work/strings"
if grep -E '/tmp/|/home/|/Users/' "$work/strings"; then
    fail 'a build path is in the module or in BUILD-INFO.txt'
fi

cd "$work/first/source"
gcc -std=c11 -O2 -Wall -Wextra -Wpedantic -Wconversion -Werror -Isrc \
    -isystem third_party/libretro tests/libretro_smoke.c \
    -o "$work/test/libretro_smoke" -ldl
for variant in diag nosound fault badmode latefault latemode; do
    "$work/first/fixture" "$variant" >"$work/test/$variant.mhd"
done
"$work/first/fixture" firmware >"$work/test/firmware.bin"
"$work/first/fixture" cart >"$work/test/cart.bin"
"$work/first/fixture" firmware-known >"$work/test/firmware-known.bin"
"$work/first/fixture" chr-known >"$work/test/chr-known.bin"
cmp "$work/test/diag.mhd" "$installed/content/diag.mhd" ||
    fail 'the packaged diag.mhd differs from a generated one'
"$work/test/libretro_smoke" "$installed/cores/mappyhour_libretro.so" \
    "$installed/content/diag.mhd" "$work/test/nosound.mhd" \
    "$installed/info/mappyhour_libretro.info" \
    "$work/test/fault.mhd" "$work/test/badmode.mhd" \
    "$work/test/latefault.mhd" "$work/test/latemode.mhd" "$work/test"

printf 'glibc-max %s\n' "$(sed -n 's/^glibc-max: //p' "$installed/BUILD-INFO.txt")"
printf 'compiler %s\n' "$compiler"
