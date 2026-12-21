#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

cd "${SOURCE_DIR}"

set -x

tar --use-compress-program="zstd -T0" -cf "${QUIC_ARCHIVE}" \
    "${QUIC_BUILD_DIR}"
