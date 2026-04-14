#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later

set -euo pipefail
git fetch --all -a -p
./lore/scripts/lore-update
