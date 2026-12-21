#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

if [ "${#}" -ne 2 ]; then
    printf 'Usage: checkpatch.sh <target> <depth>\n' >&2
    exit 1
fi
readonly TARGET="${1}"
readonly FETCH_DEPTH="${2}"

SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
readonly SCRIPT_DIR
readonly SOURCE_DIR="${SCRIPT_DIR}/../.."

cd "${SOURCE_DIR}"

set -x

git fetch --quiet --depth="${FETCH_DEPTH}" origin "${TARGET}"

ERROR=0
for REV in $(git rev-list --first-parent "${TARGET}..HEAD"); do
    if git rev-parse --verify --quiet "${REV}^2" >/dev/null; then
        continue
    fi
    if ! ./scripts/checkpatch.pl --color=always --no-signoff \
            --branch "${REV}^!"; then
        ERROR=1
    fi
done

exit "${ERROR}"
