#!/usr/bin/env sh

# Copyright(c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -ex

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd -P)"
readonly SCRIPT_DIR

error()
{
    printf 'Error: %s\n' "${@}" >&2
    exit 1
}

if { [ -e /etc/os-release ] && OS_RELEASE="/etc/os-release"; } || \
   { [ -e /usr/lib/os-release ] && OS_RELEASE="/usr/lib/os-release"; }; then
    # shellcheck source=/dev/null
    . "${OS_RELEASE}"

    if [ "${ID}" = "ubuntu" ]; then
        if [ "${VERSION_ID}" = "24.04" ]; then
            SUITE="noble"
            PY_HOLD_PACKAGES="python3 python3-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} python3.12 python3.12-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3.12-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3-stdlib"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3.12-stdlib"
            NATIVE_SOURCES_FILE="/etc/apt/sources.list.d/ubuntu.sources"
            NATIVE_SOURCES_SED='s/^Types:/Architectures: amd64\nTypes:/'
        elif [ "${VERSION_ID}" = "26.04" ]; then
            SUITE="resolute"
            PY_HOLD_PACKAGES="python3 python3-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} python3.14 python3.14-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3.14-minimal"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3-stdlib"
            PY_HOLD_PACKAGES="${PY_HOLD_PACKAGES} libpython3.14-stdlib"
            NATIVE_SOURCES_FILE="/etc/apt/sources.list.d/ubuntu.sources"
            NATIVE_SOURCES_SED='s/^Types:/Architectures: amd64\nTypes:/'
        else
            error "Unsupported operating system"
        fi

        cat > /etc/apt/sources.list.d/arm64.sources << EOF
Types: deb
URIs: http://ports.ubuntu.com/ubuntu-ports/
Suites: ${SUITE} ${SUITE}-updates ${SUITE}-security ${SUITE}-backports
Components: main universe multiverse restricted
Architectures: arm64
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF

        dpkg --add-architecture arm64
        sed -i "${NATIVE_SOURCES_SED}" "${NATIVE_SOURCES_FILE}"
        apt-get --yes update
        # shellcheck disable=SC2086
        apt-mark hold ${PY_HOLD_PACKAGES}
        apt-get --yes install --no-install-recommends \
            gcc-aarch64-linux-gnu \
            g++-aarch64-linux-gnu \
            libasound2-dev:arm64 \
            libattr1-dev:arm64 \
            libcap-ng-dev:arm64 \
            libepoxy-dev:arm64 \
            libfdt-dev:arm64 \
            libglib2.0-dev:arm64 \
            libpixman-1-dev:arm64 \
            libpng-dev:arm64 \
            libpulse-dev:arm64 \
            libslirp-dev:arm64 \
            libudev-dev:arm64 \
            libvirglrenderer-dev:arm64 \
            zlib1g-dev:arm64
        git config --system --add safe.directory "*"
    else
        error "Unsupported operating system"
    fi
else
    error "Unsupported operating system"
fi
