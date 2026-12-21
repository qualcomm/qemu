#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

. "${SCRIPT_DIR}/util/qemu-version.sh"

cd "${SOURCE_DIR}"

readonly BUILD_DIR="${PWD}/${QUIC_BUILD_DIR}"
TARBALL_PREFIX="$(basename "${QUIC_BUILD_DIR}")"
readonly TARBALL_PREFIX

build()
{
    set -x
    ./quic/build.sh -b "${BUILD_DIR}" configure "${QUIC_BUILD_CONFIG}" \
        ${QUIC_BUILD_EXTRA_ARGS:+"${QUIC_BUILD_EXTRA_ARGS}"}
    ./quic/build.sh -b "${BUILD_DIR}" build
    if [ -n "${QUIC_BUILD_TESTS:-}" ]; then
        make --directory "${BUILD_DIR}" --keep-going \
            --jobs "$(getconf _NPROCESSORS_ONLN)" check-build
    fi
    ./quic/build.sh -b "${BUILD_DIR}" install
    case "${QUIC_PLATFORM}" in
        windows-*)
            cp quic/install_win_deps.ps1 quic/mingw_packages.json.txt \
                "${BUILD_DIR}/install/"
            ;;
        *) ;;
    esac
    ./quic/create-tarball.sh -b "${BUILD_DIR}" \
        -p "${TARBALL_PREFIX}" -v "${QEMU_VERSION}"
}

mkdir -p "${BUILD_DIR}"

FAILED="$(mktemp)"
readonly FAILED

{
    build
    rm -f "${FAILED}"
} 2>&1 | tee "${BUILD_DIR}/build.log"

if [ -e "${FAILED}" ]; then
    rm -f "${FAILED}"
    exit 1
fi
