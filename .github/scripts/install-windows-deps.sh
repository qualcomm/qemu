#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

cd "${SOURCE_DIR}"

readonly ARCHIVE="${QUIC_WINDOWS_DEPS_ARCHIVE}"

set -x

# actions/cache restores the archive if the cache has it. Otherwise, install
# the dependencies and make the archive, which actions/cache then saves.
if [ -e "${ARCHIVE}" ]; then
    sudo tar --extract --file "${ARCHIVE}" --directory /
else
    sudo ./quic/install-windows-deps.sh quic/mingw_packages.json.txt \
        x86_64 aarch64
    sudo tar --create --file "${ARCHIVE}" --directory / \
        opt/llvm-mingw clang64 clangarm64 \
        usr/local/bin/x86_64-w64-mingw32-pkg-config \
        usr/local/bin/aarch64-w64-mingw32-pkg-config
    sudo chown "$(id -u):$(id -g)" "${ARCHIVE}"
fi

printf '%s\n' /opt/llvm-mingw/bin >> "${GITHUB_PATH}"
