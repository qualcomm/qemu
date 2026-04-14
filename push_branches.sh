#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
GITUSER=$USER
[ "$GITUSER" == "user" ] && GITUSER=pbouvier

# for-each-ref reads both loose refs and .git/packed-refs
branches=$(git for-each-ref --format='%(refname:lstrip=2)' \
               "refs/heads/$GITUSER/" |
           grep -v "^$GITUSER/series/" |
           grep -v "^$GITUSER/pr/")
echo "qualcomm/qemu:"
echo "$branches"
git push -f origin $branches
echo "---------------------------------"
echo "qemu-ci: $GITUSER/qemu-ci -> ci"
git push -f qemu-ci $GITUSER/qemu-ci:ci
echo "---------------------------------"
