#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

. "${SCRIPT_DIR}/util/retry.sh"

cd "${SOURCE_DIR}"

export DEBIAN_FRONTEND=noninteractive
export HOMEBREW_NO_AUTO_UPDATE=1

readonly INSTALL_DIR="${PWD}/${QUIC_BUILD_DIR}/install"

set -x

case "${QUIC_PLATFORM}" in
    macOS*)
        retry brew install zstd
        "${SCRIPT_DIR}/util/unpack-build-dir.sh"
        retry ./quic/install-macos-runtime-deps.sh
        "${INSTALL_DIR}/bin/qemu-system-hexagon" --help
        ;;
    *)
        retry apt-get --yes update
        retry apt-get --yes install --no-install-recommends zstd
        "${SCRIPT_DIR}/util/unpack-build-dir.sh"
        retry ./quic/install-runtime-deps.sh
        "${INSTALL_DIR}/bin/qemu-system-hexagon" --help
        "${INSTALL_DIR}/bin/qemu-hexagon" --help
        ;;
esac
