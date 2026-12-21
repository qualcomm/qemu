#!/usr/bin/env sh

# Copyright(c) 2026 Qualcomm Innovation Center, Inc. All Rights Reserved.
# SPDX-License-Identifier: GPL-2.0-or-later

set -eu

export HOMEBREW_NO_AUTO_UPDATE=1
export HOMEBREW_NO_ENV_HINTS=1
export HOMEBREW_NO_INSTALL_CLEANUP=1

if [ "$(uname -s)" != "Darwin" ]; then
    printf '%s\n' "Error: Unsupported operating system" >&2
    exit 1
fi

if ! command -v brew >/dev/null 2>&1; then
    printf '%s\n' "Error: Homebrew is not installed" >&2
    exit 1
fi

brew trust qqvp/qqvp
brew install sdl2-compat
