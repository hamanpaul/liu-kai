param([Parameter(Mandatory=$true)][string]$ToolchainBin,
      [Parameter(Mandatory=$true)][string]$WorkDir)
$ErrorActionPreference='Stop'
& (Join-Path $PSScriptRoot 'run-tsf-stale-composition-tests.ps1') `
    -ToolchainBin $ToolchainBin -WorkDir $WorkDir -Scenario host-terminated-focus-only
