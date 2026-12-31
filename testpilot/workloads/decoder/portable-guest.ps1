$ErrorActionPreference = 'Stop'
& powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File C:\Packet\run-portable-input-tests.ps1 `
    -Package C:\Packet\portable.zip -Runner C:\Packet\portable_input_tests.exe -OutputDir C:\Results *> C:\Results\guest.log
# The host reads result.json, so failed items are reported by name instead of as a guest failure.
if (-not (Test-Path C:\Results\result.json)) { exit 1 }
