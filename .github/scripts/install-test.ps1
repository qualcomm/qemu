# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "util/retry.ps1")

Set-Location (Join-Path $PSScriptRoot "../..")

$InstallDir = Join-Path (Get-Location) "$env:QUIC_BUILD_DIR/install"

# tar cannot create the symlinks of the build directory on Windows, so unpack
# only the install directory.
& ./quic/msys2-ucrt64.ps1 ./.github/scripts/util/unpack-build-dir.sh `
    "$env:QUIC_BUILD_DIR/install"
if ($LASTEXITCODE -ne 0) {
    throw "unpack-build-dir.sh failed with exit code $LASTEXITCODE"
}

Invoke-Retry { & ./quic/install_win_deps.ps1 -InstallDir $InstallDir }

& (Join-Path $InstallDir "qemu-system-hexagon.exe") --help
if ($LASTEXITCODE -ne 0) {
    throw "qemu-system-hexagon.exe --help failed with exit code $LASTEXITCODE"
}
