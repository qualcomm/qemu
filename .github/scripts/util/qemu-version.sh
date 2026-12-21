#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

if [ "${GITHUB_REF_TYPE:-}" = "tag" ]; then
    QEMU_VERSION="${GITHUB_REF_NAME#qemu-hexagon-}"
else
    QEMU_VERSION=""
fi
# shellcheck disable=SC2034
readonly QEMU_VERSION
