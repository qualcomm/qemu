#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Boot a Linux kernel on aarch64 cpu of heterogeneous machine, with riscv64
# cpu printing a message every second (exit with Ctrl-a x).
# Usage: heterogeneous_linux.sh <aarch64 kernel> [extra QEMU arguments]

set -euo pipefail

if [ $# -lt 1 ]; then
    echo "usage: $0 <aarch64 kernel> [extra QEMU arguments]"
    exit 1
fi

src=$(readlink -f "$(dirname "$0")")
kernel=$1
shift

LINUX_AARCH64=$kernel exec "$src/heterogeneous.sh" "$@"
