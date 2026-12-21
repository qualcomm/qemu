#!/usr/bin/env sh

# Copyright(c) 2025 Qualcomm Innovation Center, Inc. All Rights Reserved.
# SPDX-License-Identifier: GPL-2.0-or-later

set -ex

export DEBIAN_FRONTEND=noninteractive

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -P)"
readonly SCRIPT_DIR

error()
{
    printf 'Error: %s\n' "${@}" >&2
    exit 1
}

if [ "$(uname -s)" = "Darwin" ]; then
    brew install bison glib ninja pixman pkgconf sdl2-compat zstd
elif { [ -e /etc/os-release ] && OS_RELEASE="/etc/os-release"; } || \
   { [ -e /usr/lib/os-release ] && OS_RELEASE="/usr/lib/os-release"; }; then
    # shellcheck source=/dev/null
    . "${OS_RELEASE}"

    if [ "${ID}" = "ubuntu" ]; then
        apt-get --yes update

        if [ "${VERSION_ID}" = "24.04" ]; then
            apt-get --yes install --no-install-recommends \
                bison build-essential cmake flex git libasound2-dev \
                libcap-ng-dev libepoxy-dev libglib2.0-dev libgtk-3-dev \
                libpixman-1-dev libsdl2-dev libpng-dev libpulse-dev \
                libslirp-dev libudev-dev libvirglrenderer-dev ninja-build \
                pkg-config python3 python3-tomli python3-venv unzip
        elif [ "${VERSION_ID}" = "26.04" ]; then
            apt-get --yes install --no-install-recommends \
                bison build-essential cmake flex git libasound2-dev \
                libcap-ng-dev libepoxy-dev libglib2.0-dev libpng-dev \
                libpulse-dev libslirp-dev libudev-dev libvirglrenderer-dev \
                ninja-build pkg-config python3 python3-tomli python3-venv unzip
        else
            error "Unsupported operating system"
        fi
    else
        error "Unsupported operating system"
    fi
else
    error "Unsupported operating system"
fi
