#!/usr/bin/env sh

# Copyright(c) 2026 Qualcomm Innovation Center, Inc. All Rights Reserved.
# SPDX-License-Identifier: GPL-2.0-or-later

set -ex

export DEBIAN_FRONTEND=noninteractive

unsupported_operating_system() {
    printf "%s\n" "Error: Unsupported operating system" >&2
    exit 1
}

if { [ -e /etc/os-release ] && OS_RELEASE="/etc/os-release"; } || \
   { [ -e /usr/lib/os-release ] && OS_RELEASE="/usr/lib/os-release"; }; then
    # shellcheck source=/dev/null
    . "${OS_RELEASE}"

    if [ "${ID}" = "ubuntu" ]; then
        apt-get --yes update

        if [ "${VERSION_ID}" = "24.04" ]; then
            apt-get --yes install --no-install-recommends \
                libapparmor1 libasound2t64 libasyncns0 libbsd0 libcap2 \
                libdbus-1-3 libdrm2 libepoxy0 libexpat1 libflac12t64 \
                libgbm1 libgcrypt20 libglib2.0-0t64 libgpg-error0 \
                liblz4-1 liblzma5 libmd0 libmp3lame0 libmpg123-0t64 \
                libogg0 libopus0 libpcre2-8-0 libpulse0 libslirp0 \
                libsndfile1 libsystemd0 libvirglrenderer1 libvorbis0a \
                libvorbisenc2 libvulkan1 libx11-6 libx11-xcb1 libxau6 \
                libxcb1 libxdmcp6 libzstd1 zlib1g
        elif [ "${VERSION_ID}" = "26.04" ]; then
            apt-get --yes install --no-install-recommends \
                libapparmor1 libasound2t64 libasyncns0 libatomic1 \
                libdbus-1-3 libdrm2 libepoxy0 libexpat1 libflac14 \
                libgbm1 libgcc-s1 libglib2.0-0t64 libmp3lame0 \
                libmpg123-0t64 libogg0 libopus0 libpcre2-8-0 libpulse0 \
                libslirp0 libsndfile1 libsystemd0 libva-drm2 libva2 \
                libvirglrenderer1 libvorbis0a libvorbisenc2 libvulkan1 \
                libx11-6 libx11-xcb1 libxau6 libxcb1 libxdmcp6 zlib1g
        else
            unsupported_operating_system
        fi
    else
        unsupported_operating_system
    fi
else
    unsupported_operating_system
fi
