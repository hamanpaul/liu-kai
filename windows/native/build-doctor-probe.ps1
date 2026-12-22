param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [string]$OutputRoot = ''
)
$ErrorActionPreference = 'Stop'
$buildRoot = [IO.Path]::GetFullPath("$PSScriptRoot\..\build")
$outputRoot = if ($OutputRoot) { [IO.Path]::GetFullPath($OutputRoot) } else { "$buildRoot\doctor-p0" }
if (-not $outputRoot.StartsWith("$buildRoot\", 'OrdinalIgnoreCase')) {
    throw 'Doctor probe output must stay below windows\build.'
}
[IO.Directory]::CreateDirectory($outputRoot) | Out-Null
$output = "$outputRoot\probe-$([Guid]::NewGuid().ToString('N'))"
$setupName = 'WuGai-doctor-p0-x64-Setup.exe'
& "$PSScriptRoot\build-fresh-release.ps1" -ToolchainBin $ToolchainBin -Version '0.1.1-doctor-p0' `
    -OutputDir $output -SetupName $setupName
if ($LASTEXITCODE -ne 0) { throw 'Doctor probe build failed.' }
[pscustomobject]@{
    output=$output
    setup="$output\$setupName"
    install_note='Sandbox/dev environment only; this script does not register or install the DLL.'
} | ConvertTo-Json
