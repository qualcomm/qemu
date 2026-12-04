#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Boot Linux kernels concurrently on heterogeneous machine: one on aarch64 cpu,
# and one on riscv64 cpu, started by OpenSBI.
#
# Consoles are shown in a tmux window:
#   +------------------- qemu -------------------+
#   | QEMU output and monitor (exit: Ctrl-a x)   |
#   +------ aarch64 ------+------ riscv64 -------+
#   | aarch64 console     | riscv64 console      |
#   +---------------------+----------------------+
# Without tmux or a terminal, aarch64 console is on stdio, and riscv64 one
# goes to SERIAL_RISCV64 (see heterogeneous.sh, default: file in build
# directory).
#
# Usage: heterogeneous_linux.sh <aarch64 kernel> <riscv64 kernel> \
#                               <riscv64 OpenSBI fw_dynamic> \
#                               [extra QEMU arguments]

set -euo pipefail

if [ $# -lt 3 ]; then
    echo "usage: $0 <aarch64 kernel> <riscv64 kernel>" \
         "<riscv64 OpenSBI fw_dynamic> [extra QEMU arguments]"
    exit 1
fi

src=$(readlink -f "$(dirname "$0")")
export LINUX_AARCH64 LINUX_RISCV64 OPENSBI_RISCV64
LINUX_AARCH64=$(readlink -f "$1")
LINUX_RISCV64=$(readlink -f "$2")
OPENSBI_RISCV64=$(readlink -f "$3")
shift 3

if ! command -v tmux > /dev/null || ! [ -t 0 ] || ! [ -t 1 ]; then
    exec "$src/heterogeneous.sh" "$@"
fi

# Console panes: QEMU uses their terminal directly as serial port, and they
# run a command which never reads input, so keys typed there go to the cpu.
console_cmd='exec sleep infinity'
if [ -n "${TMUX:-}" ]; then
    # already in tmux: use a new window of current session
    aarch64_pane=$(tmux new-window -d -P -F '#{pane_id}' -n heterogeneous \
                   "$console_cmd")
    attach=(tmux select-window -t "$aarch64_pane")
    close=(tmux kill-window -t "$aarch64_pane")
else
    session=heterogeneous-$$
    aarch64_pane=$(tmux new-session -d -P -F '#{pane_id}' -s "$session" \
                   -x "$(tput cols)" -y "$(tput lines)" "$console_cmd")
    attach=(tmux attach-session -t "$session")
    close=(tmux kill-session -t "$session")
fi
riscv64_pane=$(tmux split-window -h -P -F '#{pane_id}' -t "$aarch64_pane" \
               "$console_cmd")
aarch64_tty=$(tmux display-message -p -t "$aarch64_pane" '#{pane_tty}')
riscv64_tty=$(tmux display-message -p -t "$riscv64_pane" '#{pane_tty}')

# Top pane, full width: QEMU itself (build output, messages and monitor).
# Window is closed when QEMU exits.
# Panes are started by tmux server, so environment must be passed explicitly.
qemu_cmd=$(printf '%q ' env LINUX_AARCH64="$LINUX_AARCH64" \
                        LINUX_RISCV64="$LINUX_RISCV64" \
                        OPENSBI_RISCV64="$OPENSBI_RISCV64" \
                        SERIAL_AARCH64="$aarch64_tty" \
                        SERIAL_RISCV64="$riscv64_tty" \
                        "$src/heterogeneous.sh" "$@")
qemu_cmd+="; $(printf '%q ' "${close[@]}")"
qemu_pane=$(tmux split-window -v -b -f -l 40% -P -F '#{pane_id}' \
            -c "$PWD" -t "$aarch64_pane" "$qemu_cmd")

tmux set-option -w -t "$qemu_pane" pane-border-status top
tmux select-pane -t "$aarch64_pane" -T aarch64
tmux select-pane -t "$riscv64_pane" -T riscv64
tmux select-pane -t "$qemu_pane" -T qemu
"${attach[@]}"
