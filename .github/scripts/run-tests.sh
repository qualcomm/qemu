#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

cd "${SOURCE_DIR}"

readonly BUILD_DIR="${PWD}/${QUIC_BUILD_DIR}"
readonly MESON="${BUILD_DIR}/pyvenv/bin/meson"

export QEMU_TEST_ALLOW_LARGE_STORAGE=1
export QEMU_TEST_ALLOW_UNTRUSTED_CODE=1

set -x

"${SCRIPT_DIR}/util/unpack-build-dir.sh"

for TEST in ${QUIC_TESTS}; do
    case "${TEST}" in
        check)
            "${MESON}" test -C "${BUILD_DIR}" --no-rebuild --verbose \
                --no-suite tcg
            ;;
        check-tcg)
            "${MESON}" test -C "${BUILD_DIR}" --no-rebuild --verbose \
                --suite tcg
            ;;
        check-functional)
            set -- "${MESON}" test -C "${BUILD_DIR}" --no-rebuild \
                --setup thorough --suite func-thorough --print-errorlogs
            for EXCLUDE in ${QUIC_FUNCTIONAL_EXCLUDE:-} \
                ${QUIC_FUNCTIONAL_EXCLUDE_BUILD:-}; do
                set -- "${@}" --exclude "${EXCLUDE}"
            done
            "${@}"
            ;;
        *)
            printf 'Error: unknown test: %s\n' "${TEST}" >&2
            exit 1
            ;;
    esac
done
