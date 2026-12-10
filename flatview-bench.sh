#!/bin/bash
#
# Measure the boot time of a q35 guest with many virtio-pci devices, to
# highlight the cost of FlatView rendering on memory transaction commits.
#
# Each virtio-pci device owns an AddressSpace (modern_cfg_mem_as) with a
# unique root, so every memory transaction commit renders one FlatView per
# device. Each device also triggers ~11 commits (7 while QEMU creates the
# machine, 4 when the guest programs it), making the boot quadratic in the
# number of devices.
#
# The guest boots a Linux kernel without a rootfs: it panics once PCI
# enumeration is done, and QEMU exits (panic=-1 + -no-reboot).
#
# Usage: flatview-bench.sh [-v] <qemu-system-x86_64> <ndev>
#   -v: show the full guest boot log (accepted anywhere). This drops "quiet"
#       from the kernel command line, so the guest prints a lot more on the
#       serial port and boot times are not comparable with non -v runs.
#   e.g. flatview-bench.sh ./build/qemu-system-x86_64 400
#
# SPDX-License-Identifier: GPL-2.0-or-later

set -euo pipefail

VERBOSE=false
args=()
for arg in "$@"; do
    case $arg in
    -v) VERBOSE=true ;;
    *) args+=("$arg") ;;
    esac
done
set -- "${args[@]+"${args[@]}"}"
if [ $# -ne 2 ] || ! [[ $2 =~ ^[0-9]+$ ]]; then
    echo "usage: $0 [-v] <qemu-system-x86_64> <ndev>" >&2
    exit 1
fi
QEMU=$1
NDEV=$2

KERNEL_URL=https://storage.tuxboot.com/kernels/20260930/6.18.54/x86_64/bzImage
CACHE=${XDG_CACHE_HOME:-$HOME/.cache}/flatview-bench
KERNEL=$CACHE/bzImage

mkdir -p "$CACHE"
if [ ! -f "$KERNEL" ]; then
    # download to a temporary name so an interrupted wget is not reused
    wget -q -O "$KERNEL.tmp" "$KERNEL_URL"
    mv "$KERNEL.tmp" "$KERNEL"
fi

# pcie.0 slots 3..29 (8 functions each), then a pci-bridge at slot 0x1e
ROOT_DEVS=$((27 * 8))
MAX_DEVS=$((ROOT_DEVS + 31 * 8))

device_args()
{
    local ndev=$1 i bus slot fn mf
    if [ "$ndev" -gt "$ROOT_DEVS" ]; then
        echo "-device pci-bridge,id=br0,chassis_nr=1,addr=0x1e"
    fi
    for ((i = 0; i < ndev; i++)); do
        if [ $i -lt $ROOT_DEVS ]; then
            bus=pcie.0 slot=$((3 + i / 8)) fn=$((i % 8))
        else
            bus=br0 slot=$((1 + (i - ROOT_DEVS) / 8)) fn=$(((i - ROOT_DEVS) % 8))
        fi
        mf=; [ $fn -eq 0 ] && mf=,multifunction=on
        printf -- "-device virtio-rng-pci,bus=%s,addr=0x%x.%d%s\n" \
               $bus $slot $fn $mf
    done
}

CONSOLE=$(mktemp)
trap 'rm -f "$CONSOLE"' EXIT

if [ "$NDEV" -gt "$MAX_DEVS" ]; then
    echo "ndev=$NDEV exceeds max $MAX_DEVS" >&2
    exit 1
fi

ENDTIME=$CONSOLE.end
trap 'rm -f "$CONSOLE" "$ENDTIME"' EXIT

APPEND="console=ttyS0 panic=-1"
if ! $VERBOSE; then
    APPEND="$APPEND quiet"
fi

start=$(date +%s.%N)
# shellcheck disable=SC2046
(
    timeout 3600 "$QEMU" -M q35 -accel tcg -m 2G \
        -display none -nodefaults -net none -no-reboot \
        -kernel "$KERNEL" -append "$APPEND" \
        -serial "file:$CONSOLE" \
        $(device_args "$NDEV")
    date +%s.%N > "$ENDTIME"
) &
qemu_pid=$!
if $VERBOSE; then
    # follow the console until QEMU exits, then flush the remaining lines
    tail -n +1 -f --pid=$qemu_pid "$CONSOLE"
fi
wait $qemu_pid
end=$(cat "$ENDTIME")

if ! grep -q "Kernel panic - not syncing: VFS" "$CONSOLE"; then
    echo "guest did not reach the expected panic" >&2
    tail -20 "$CONSOLE" >&2
    exit 1
fi
printf "ndev=%s boot_time=%.1fs\n" "$NDEV" "$(awk "BEGIN { print $end - $start }")"
