#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Fetch what build.py needs into one directory (Linux x86_64), from the makers' public download sites, pinned:
#   tools.sh <dir>        then: export SLC=<dir>/slc-cli/slc SISDK=<dir>/sdk GCC_DIR=<dir>/gcc PATH=<dir>/java21/jre/bin:$PATH
#                               SLC_TOOL_PATHS=<dir>/python:<dir>/java21:<dir>/slc-cli
# The CI caches <dir>. Needs curl, unzip and xz.
set -euo pipefail
D=${1:?usage: tools.sh <dir>}
SDK_VERSION=2026.6.2
SL=https://updates.silabs.com/studio/v6/updates/update_site/archives
mkdir -p "$D" && cd "$D"

get() {  # url sha256 file
    curl -fsSL --retry 3 -o "$3" "$1"
    echo "$2  $3" | sha256sum -c --quiet
}

if [ ! -x slc-cli/slc ]; then
    get $SL/slc-cli/6.0.22/slc-cli.linux.gtk.x86_64.zip f05e078b369d7e7dbfa31bdd2ad8edf61f04a9291393deab4702137639ba7d19 slc.zip
    get $SL/java21/21.0.6/linux.x86_64_21.0.6.zip 5382fa98bcc66fc3aef48792a3e84328eca16afa9bf97517527e92812516ee50 jre.zip
    # slc runs the SDK's template generators with this Python, which it finds as an adapter pack beside slc-cli
    get $SL/python/3.10.3/python.3.10.3.gtk.linux.x86_64.zip 26f56b1cfa05b2b3b7dafb2c2a5e3c19498389c34dfe68be800f71f476c86363 python.zip
    for z in slc:slc-cli jre:java21 python:python; do
        rm -rf "${z#*:}" t && mkdir t && unzip -q "${z%%:*}.zip" -d t
        if [ "$(ls t | wc -l)" = 1 ] && [ -d "t/$(ls t)" ]; then mv "t/$(ls t)" "${z#*:}"; rmdir t; else mv t "${z#*:}"; fi
        rm "${z%%:*}.zip"
    done
fi

if [ ! -x gcc/bin/arm-none-eabi-gcc ]; then
    get https://developer.arm.com/-/media/Files/downloads/gnu/14.2.rel1/binrel/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi.tar.xz \
        62a63b981fe391a9cbad7ef51b17e49aeaa3e7b0d029b36ca1e9c3b2a9b78823 gcc.tar.xz
    rm -rf gcc && mkdir gcc && tar -xJf gcc.tar.xz --strip-components=1 -C gcc && rm gcc.tar.xz
fi

if [ ! -d sdk/platform_core ]; then
    # The SDK is a conan package. Its revisions (from conan.silabs.net's REST API: .../latest, .../search) are content
    # hashes, so this URL names exactly these bytes.
    S=https://conan.silabs.net/v2/conans/simplicity-sdk/$SDK_VERSION/silabs/_
    S=$S/revisions/01d3aa603a2e4de672a78e22a49af1d2/packages/d174c6c754e8f78a6f4119a6c96fdf96988f562b
    # (and checked here like the rest: the revision ids are the server's word; sha256 taken 2026-12-31, 836731093 bytes)
    get "$S/revisions/6282063cc48b077ae94090d823619e99/files/conan_package.tgz" \
        fdf73bfb67c722c1654a73a86559d38a330e4dfc0fba580531c32b311793c192 sdk.tgz
    rm -rf sdk && mkdir sdk && tar -xzf sdk.tgz -C sdk && rm sdk.tgz
fi
echo "tools in $D: SDK $SDK_VERSION, $(gcc/bin/arm-none-eabi-gcc --version | head -1)"
