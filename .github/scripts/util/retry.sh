#!/usr/bin/env sh

# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

retry()
{
    ATTEMPT=1
    until "${@}"; do
        if [ "${ATTEMPT}" -ge "${RETRY_ATTEMPTS:-3}" ]; then
            printf 'Error: failed after %s attempts: %s\n' \
                "${ATTEMPT}" "${*}" >&2
            return 1
        fi
        printf 'Attempt %s of %s failed, retry in %s seconds: %s\n' \
            "${ATTEMPT}" "${RETRY_ATTEMPTS:-3}" "${RETRY_DELAY:-60}" \
            "${*}" >&2
        ATTEMPT=$((ATTEMPT + 1))
        sleep "${RETRY_DELAY:-60}"
    done
}
