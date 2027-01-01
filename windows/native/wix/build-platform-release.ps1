param(
    [Parameter(Mandatory)][string]$WixExe,
    [Parameter(Mandatory)][string]$BalExtension,
    [Parameter(Mandatory)][string]$ToolchainBin,
    [Parameter(Mandatory)][string]$R64Msi,
    [Parameter(Mandatory)][string]$OutputDir,
    [string]$Tag
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\wix-common.ps1"
$version = [IO.File]::ReadAllText("$windowsRoot\VERSION").Trim()
Assert-Build ($version -cmatch '^(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,4})$') `
    'windows/VERSION must be a three-part release version.'
$major, $minor, $build = (70 + $Matches[1]), [int]$Matches[2], (2 + $Matches[3])
Assert-Build ($major -le 255 -and $minor -le 255 -and $build -le 65535) `
    'Release version exceeds Windows Installer version limits.'
$msiVersion = "$major.$minor.$build"
$expectedTag = "windows-v$version"
Assert-Build (-not $Tag -or $Tag -ceq $expectedTag) "Tag must match windows/VERSION: $expectedTag"
$commit = & git -C $windowsRoot rev-parse HEAD
Assert-Build ($LASTEXITCODE -eq 0 -and $commit -cmatch '^[0-9a-f]{40}$') 'Could not identify source commit.'
$changes = & git -C $windowsRoot status --porcelain --untracked-files=all -- .
Assert-Build ($LASTEXITCODE -eq 0 -and -not $changes) 'Build Windows releases from a clean Windows source tree.'
$output = [IO.Path]::GetFullPath($OutputDir)
Assert-Build (-not (Test-Path -LiteralPath $output)) "Output directory already exists: $output"
[IO.Directory]::CreateDirectory($output) | Out-Null
$toolchain = Resolve-Existing $ToolchainBin
$oldPath = $env:PATH
try {
    $env:PATH = "$toolchain;$oldPath"
    & "$windowsRoot\native\build-fresh-release.ps1" -ToolchainBin $toolchain -Version $version `
        -OutputDir "$output\source" -SetupName "WuGai-$version-x64-Setup.exe" -SourceCommit $commit
    & "$PSScriptRoot\build-installer.ps1" -ToolchainBin $toolchain -WixExe $WixExe -BalExtension $BalExtension `
        -R64Msi $R64Msi -SourceBundle "$output\source\bundle" -OutputDir "$output\wix" -MsiVersion $msiVersion `
        -PublishBuild
} finally { $env:PATH = $oldPath }
[IO.Directory]::CreateDirectory("$output\release") | Out-Null
$setup, $portable = 'setup.exe', 'portable.zip' | ForEach-Object { "liu-kai-windows-$version-x64-$_" }
Copy-Item -LiteralPath "$output\wix\LiuKai-win-setup.exe" -Destination "$output\release\$setup"
Copy-Item -LiteralPath "$output\source\$portable" -Destination "$output\release"
[IO.File]::WriteAllText("$output\release\SHA256SUMS.txt",
    -join ($setup, $portable | ForEach-Object { "$(Get-Sha256 "$output\release\$_")  $_`n" }))
[IO.File]::WriteAllLines("$output\release\SOURCE.txt", [string[]]("source_commit=$commit", "tag=$expectedTag",
    "package_version=$version", "msi_version=$msiVersion", 'wix=6.0.2'))
