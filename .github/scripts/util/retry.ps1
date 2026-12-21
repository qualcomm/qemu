# Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
# SPDX-License-Identifier: GPL-2.0-or-later

function Invoke-Retry
{
    param([Parameter(Mandatory)][scriptblock]$Command)

    $Attempts = 3
    if ($env:RETRY_ATTEMPTS) {
        $Attempts = [int]$env:RETRY_ATTEMPTS
    }
    $Delay = 60
    if ($env:RETRY_DELAY) {
        $Delay = [int]$env:RETRY_DELAY
    }

    for ($Attempt = 1; ; $Attempt++) {
        $global:LASTEXITCODE = 0
        try {
            & $Command
            if ($LASTEXITCODE -eq 0) {
                return
            }
            $Message = "exit code $LASTEXITCODE"
        } catch {
            $Message = $_.Exception.Message
        }
        if ($Attempt -ge $Attempts) {
            throw "Failed after $Attempt attempts: $Message"
        }
        Write-Host ("Attempt $Attempt of $Attempts failed, retry in " +
            "$Delay seconds: $Message")
        Start-Sleep -Seconds $Delay
    }
}
