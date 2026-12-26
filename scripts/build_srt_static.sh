#!/bin/bash
#
# Builds libsrt, static, with Mbed TLS for its encryption, to link into Revere's
# own FFmpeg (scripts/linux/build_ffmpeg_lgpl.sh and the macOS workflow). Live
# view goes to Revere Cloud over SRT.
#
# Static, so no package gets a new dependency, and the same version everywhere:
# the distributions' own are often years old.
#
# Usage: build_srt_static.sh <prefix>
# Needs: a C and C++ compiler, cmake, git, make.

set -euo pipefail

PREFIX="$1"
JOBS="$(nproc 2>/dev/null || sysctl -n hw.ncpu)"
SRC="$(mktemp -d)"
trap 'rm -rf "$SRC"' EXIT
OPTIONS=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_PREFIX_PATH="$PREFIX")

# get <name> <repository> <tag> <the commit that tag must be>
get() {
    echo "==> $1 $3 (static, PIC)"
    git clone -q --depth 1 --branch "$3" "$2" "$SRC/$1"
    [ "$(git -C "$SRC/$1" rev-parse HEAD)" = "$4" ] || { echo "::error::$1 $3 isn't commit $4 any more"; exit 1; }
}

get mbedtls https://github.com/Mbed-TLS/mbedtls.git v3.6.8 82e69999f91126589a28b70dd75b69fbcabe2711
git -C "$SRC/mbedtls" submodule --quiet update --init --depth 1
# libsrt uses one random generator for every connection. Only with these does
# Mbed TLS let several threads use it at the same time.
printf '\n#define MBEDTLS_THREADING_C\n#define MBEDTLS_THREADING_PTHREAD\n' >> "$SRC/mbedtls/include/mbedtls/mbedtls_config.h"
cmake -S "$SRC/mbedtls" -B "$SRC/mbedtls-build" "${OPTIONS[@]}" -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DGEN_FILES=OFF \
    -DMBEDTLS_FATAL_WARNINGS=OFF
cmake --build "$SRC/mbedtls-build" --parallel "$JOBS"
cmake --install "$SRC/mbedtls-build"

get srt https://github.com/Haivision/srt.git v1.5.7 899348d8318eb9a3c5a5b6ec43c4a1114288773a
cmake -S "$SRC/srt" -B "$SRC/srt-build" "${OPTIONS[@]}" \
    -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DENABLE_APPS=OFF -DENABLE_ENCRYPTION=ON -DUSE_ENCLIB=mbedtls
cmake --build "$SRC/srt-build" --parallel "$JOBS"
cmake --install "$SRC/srt-build"

# Whoever links libsrt gets exactly these two files, with or without pkg-config's
# --static: under names of their own, no other libsrt that is installed too
# (Homebrew's) can take their place. FFmpeg's configure accepts only -l<name>.
mv "$PREFIX/lib/libsrt.a" "$PREFIX/lib/librevere_srt.a"
mv "$PREFIX/lib/libmbedcrypto.a" "$PREFIX/lib/librevere_mbedcrypto.a"
case "$(uname)" in Darwin) CXXLIB=-lc++;; *) CXXLIB=-lstdc++;; esac
sed -i.orig -E -e '/^(Libs|Libs\.private|Requires\.private):/d' "$PREFIX/lib/pkgconfig/srt.pc"
echo "Libs: -L$PREFIX/lib -lrevere_srt -lrevere_mbedcrypto $CXXLIB -lm -lpthread" >> "$PREFIX/lib/pkgconfig/srt.pc"
