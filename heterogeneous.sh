#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build qemu-system and bare metal tests, then run them on heterogeneous
# machine (aarch64 + riscv64 cpus, each with its own UART). Both UARTs are
# multiplexed on stdio.
# Tests to run are selected with TESTS (default: "hello irq").
# If LINUX_AARCH64 is set, boot this Linux kernel on aarch64 cpu instead, with
# riscv64 cpu printing a message every second (exit with Ctrl-a x).
# Extra arguments are passed to QEMU (e.g. -accel tcg,thread=single).

set -euo pipefail

src=$(readlink -f "$(dirname "$0")")
build=$src/build
out=$build/heterogeneous-tests

if [ ! -f "$build/build.ninja" ]; then
    echo "build directory is not configured, run ./build.sh first"
    exit 1
fi

ninja -C "$build" qemu-system

mkdir -p "$out"
make -s -C "$out" -f "$src/tests/heterogeneous/Makefile"

set -x
if [ -n "${LINUX_AARCH64:-}" ]; then
    # monitor and UARTs multiplexed on stdio
    exec "$build/qemu-system" \
        -target aarch64,riscv64 -M heterogeneous -display none \
        -chardev stdio,mux=on,id=con -object monitor-hmp,id=mon,chardev=con \
        -serial chardev:con -serial chardev:con \
        -kernel "$LINUX_AARCH64" \
        -device loader,file="$out/ticker-riscv64.elf",cpu-num=1 \
        "$@"
fi

for test in ${TESTS:-hello irq}; do
    echo "== $test"
    timeout 30 "$build/qemu-system" \
        -target aarch64,riscv64 -M heterogeneous \
        -display none -monitor none \
        -chardev stdio,mux=on,id=con -serial chardev:con -serial chardev:con \
        -semihosting-config enable=on,target=native \
        -kernel "$out/$test-aarch64.elf" \
        -device loader,file="$out/$test-riscv64.elf",cpu-num=1 \
        "$@"
done
