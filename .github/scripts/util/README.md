<!--
  Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
  SPDX-License-Identifier: GPL-2.0-or-later
-->

The scripts in `.github/scripts/` use these helpers. No step calls them.
Source `qemu-version.sh` and `retry.sh` from shell scripts:

    SCRIPT_DIR="$(cd "$(dirname "${0}")" && pwd -P)"
    readonly SCRIPT_DIR
    . "${SCRIPT_DIR}/util/foo.sh"

- `qemu-version.sh`: sets `QEMU_VERSION` to the version of the tag of the
  run. For runs that are not for a tag, `QEMU_VERSION` is empty.
- `retry.sh`: `retry COMMAND...` runs `COMMAND` until it succeeds, at most
  `RETRY_ATTEMPTS` times (default 3), with `RETRY_DELAY` seconds (default 60)
  between the attempts.
- `retry.ps1`: `Invoke-Retry { COMMAND }` does the same in PowerShell.
- `unpack-build-dir.sh [PATH...]`: unpacks the build directory, or only the
  given paths in it, from the artifact `QUIC_BUILD_ARTIFACT` and deletes the
  artifact. Run it, do not source it.
