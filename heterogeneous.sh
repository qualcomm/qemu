#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build qemu-system and bare metal tests, then run them on heterogeneous
# machine (aarch64 + riscv64 cpus, each with its own UART). Both UARTs are
# multiplexed on stdio.
# Tests to run are selected with TESTS (default: "hello irq").
# If LINUX_AARCH64 is set, boot this Linux kernel on aarch64 cpu instead
# (exit with Ctrl-a x). riscv64 cpu boots Linux kernel LINUX_RISCV64 with
# OpenSBI firmware OPENSBI_RISCV64 if both are set, or prints a message every
# second otherwise.
# When booting Linux on both cpus, only aarch64 UART is on stdio, and riscv64
# one goes to SERIAL_RISCV64, a -serial backend (default: file in build
# directory, e.g. use "pty" to get a terminal).
# aarch64 UART can be sent elsewhere with SERIAL_AARCH64, a -serial backend.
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
    if [ -n "${LINUX_RISCV64:-}" ] && [ -n "${OPENSBI_RISCV64:-}" ]; then
        machine=heterogeneous,riscv-firmware=$OPENSBI_RISCV64
        machine+=,riscv-kernel=$LINUX_RISCV64
        serial_riscv64=${SERIAL_RISCV64:-file:$out/riscv64-console.log}
        riscv64=()
    else
        machine=heterogeneous
        serial_riscv64=chardev:con
        riscv64=(-device loader,file="$out/ticker-riscv64.elf",cpu-num=1)
    fi
    serial_aarch64=${SERIAL_AARCH64:-chardev:con}
    # monitor (and UARTs by default) multiplexed on stdio
    exec "$build/qemu-system" \
        -target aarch64,riscv64 -M "$machine" -display none \
        -chardev stdio,mux=on,id=con -object monitor-hmp,id=mon,chardev=con \
        -serial "$serial_aarch64" -serial "$serial_riscv64" \
        -kernel "$LINUX_AARCH64" \
        "${riscv64[@]}" \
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
