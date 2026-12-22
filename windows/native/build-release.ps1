param(
    [Parameter(Mandatory=$true)][string]$SourceBundle,
    [Parameter(Mandatory=$true)][string]$InstallerCLI,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][string]$OutputDir,
    [string]$X64BuildDir = '',
    [string]$SetupName = 'WuGai-R60.1-x64-Setup.exe'
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build-common.ps1"
$bundle = Resolve-Existing $SourceBundle
$cli = Resolve-Existing $InstallerCLI
Assert-Build ($SetupName -match '^[A-Za-z0-9._-]+\.exe$') 'Invalid setup filename.'
$output = Resolve-NewPath $OutputDir 'Output directory already exists.' 'Output parent must exist.'
$null = Read-ReleaseManifest $bundle 'Unsupported source release.' 'Invalid source path.' 'Source release mismatch: '
$sourceVersion = (Read-Json "$bundle\package\manifest.json").version
$sourceBuild = if ($X64BuildDir) { $X64BuildDir } else { "$bundle\package\versions\$sourceVersion\x64" }
$sourceBuild = Resolve-Existing $sourceBuild
$payload = "$output\bundle"
New-Item -ItemType Directory -Path $payload | Out-Null
& "$PSScriptRoot\package-windows.ps1" -X64Only -X64BuildDir $sourceBuild -CLI64Path $cli -AssetDir $sourceBuild `
    -BrandingDLLPath "$bundle\package\shared\branding.dll" -Version $Version -OutputDir "$payload\package"
Copy-Item -LiteralPath "$bundle\LiuKaiRegister.exe" -Destination $payload
foreach ($name in 'install-release', 'package-install-windows', 'uninstall-release', 'uninstall-file-recovery',
    'maintenance', 'collect-install-diagnostics') {
    Copy-Item -LiteralPath "$PSScriptRoot\$name.ps1" -Destination $payload
}
Write-ReleaseManifest $payload $Version
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = "$output\payload.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($payload, $zip, 'Optimal', $false)
$framework = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319"
$setup = "$output\$SetupName"
$references = 'System.IO.Compression', 'System.IO.Compression.FileSystem', 'System.Windows.Forms' |
    ForEach-Object { "/reference:$framework\$_.dll" }
Invoke-Native 'Setup compilation failed.' {
    & "$framework\csc.exe" /nologo /target:winexe /platform:x64 /optimize+ "/out:$setup" "/resource:$zip,payload.zip" `
        "/resource:$PSScriptRoot\collect-install-diagnostics.ps1,diagnostics.ps1" @references `
        "$PSScriptRoot\package\Setup.cs"
}
$hash = Get-Sha256 $setup
[IO.File]::WriteAllText("$output\SHA256SUMS.txt", "$hash  $SetupName`n")
$rebuilt = if ($X64BuildDir) { 'LiuKaiInstaller.exe and supplied x64 build' } else { 'LiuKaiInstaller.exe' }
[pscustomobject]@{setup=$setup; version=$Version; sha256=$hash; reused_payload_version=$sourceVersion;
    rebuilt_component=$rebuilt} | ConvertTo-Json
