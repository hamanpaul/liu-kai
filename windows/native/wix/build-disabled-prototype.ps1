param(
    [Parameter(Mandatory=$true)][string]$WixExe,
    [Parameter(Mandatory=$true)][string]$BalExtension,
    [Parameter(Mandatory=$true)][string]$SourceBundle,
    [Parameter(Mandatory=$true)][string]$OutputDir,
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [string]$MsiVersion = '64.0.0'
)
& "$PSScriptRoot\build-installer.ps1" @PSBoundParameters -R64Msi ''
