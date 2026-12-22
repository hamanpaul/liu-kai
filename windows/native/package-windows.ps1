param(
    [Parameter(Mandatory=$true)][string]$X64BuildDir,
    [Parameter(Mandatory=$false)][string]$X86BuildDir,
    [Parameter(Mandatory=$true)][string]$CLI64Path,
    [Parameter(Mandatory=$true)][string]$BrandingDLLPath,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][string]$OutputDir,
    [Parameter(Mandatory=$false)][string]$AssetDir = (Join-Path $PSScriptRoot '..\assets'),
    [switch]$X64Only
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build-common.ps1"

function Resolve-Input([string]$Path, [string]$PathType, [string]$Kind) {
    Assert-Build (Test-Path -LiteralPath $Path -PathType $PathType) "Required input $Kind is missing: $Path"
    Resolve-Existing $Path
}
function Assert-PeArchitecture([string]$Path, [string]$Architecture, [bool]$RequireDll) {
    $info = Get-PeInfo $Path
    Assert-Build ($info.architecture -eq $Architecture) ("$Architecture PE architecture mismatch for $Path " +
        "(machine=$('{0:x4}' -f $info.machine), optional=0x$('{0:x4}' -f $info.magic))")
    Assert-Build ($info.is_dll -eq $RequireDll) "PE DLL/executable type mismatch for $Path"
}

Assert-Build ($Version -match '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$') "Unsafe package version: $Version"
$roots = [ordered]@{x64=Resolve-Input $X64BuildDir Container directory}
$assetRoot = Resolve-Input $AssetDir Container directory
if (-not $X64Only) { $roots.x86 = Resolve-Input $X86BuildDir Container directory }
$cli = Resolve-Input $CLI64Path Leaf file
$branding = Resolve-Input $BrandingDLLPath Leaf file
Assert-Build ($OutputDir -match '^(?:[A-Za-z]:[\\/]|[\\/]{2}[^\\/]+[\\/][^\\/]+(?:[\\/]|$))') `
    'OutputDir must be an absolute path'
$output = Resolve-NewPath $OutputDir 'Output already exists; refusing to overwrite: {0}' `
    'Output parent directory must already exist: {1}'
# The output does not exist yet, so only an output inside an input directory can overlap.
foreach ($root in $roots.Values) {
    Assert-Build (-not $output.StartsWith($root.TrimEnd('\') + '\', 'OrdinalIgnoreCase')) `
        "Output must not overlap an input directory: $root"
}
Assert-PeArchitecture $cli 'x64' $false
$brand = Get-PeInfo $branding
Assert-Build ($brand.architecture -and $brand.is_dll -and $brand.entry_point -eq 0 -and $brand.sections.Count -eq 1 -and
    $brand.sections[0].name -eq '.rsrc' -and -not $brand.sections[0].executable) `
    'Branding DLL must be resource-only: zero entry point, exactly one non-executable .rsrc section'

# Package-relative destination of every input file.
$sources = [ordered]@{'shared\branding.dll'=$branding; 'LiuKaiInstaller.exe'=$cli}
$hashes = @{}
foreach ($architecture in $roots.Keys) {
    foreach ($name in $packageBinaries + $packageAssets) {
        $directory = if ($name -like 'phonetic-candidates*') { $assetRoot } else { $roots[$architecture] }
        $sources["versions\$Version\$architecture\$name"] = Resolve-Input "$directory\$name" Leaf file
    }
    foreach ($name in $packageBinaries) {
        Assert-PeArchitecture $sources["versions\$Version\$architecture\$name"] $architecture ($name -like '*.dll')
    }
}
foreach ($source in $sources.Values) { $hashes[$source] = Get-Sha256 $source }
if (-not $X64Only) {
    foreach ($name in $packageAssets) {
        $x64Hash, $x86Hash = 'x64', 'x86' | ForEach-Object {
            $hashes[$sources["versions\$Version\$_\$name"]].ToUpperInvariant()
        }
        Assert-Build ($x64Hash -eq $x86Hash) "Architecture data mismatch for $name (x64=$x64Hash, x86=$x86Hash)"
    }
}

$stage = Join-Path (Split-Path -Parent $output) `
    ".$(Split-Path -Leaf $output).stage-$([Guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    foreach ($relative in $sources.Keys) {
        $destination = "$stage\$relative"
        [IO.Directory]::CreateDirectory((Split-Path -Parent $destination)) | Out-Null
        Copy-Item -LiteralPath $sources[$relative] -Destination $destination
        Assert-Build ((Get-Sha256 $destination) -eq $hashes[$sources[$relative]]) `
            "Input changed while staging: $($sources[$relative])"
    }
    $manifest = [ordered]@{
        format='liukai-windows-package-v1'
        version=$Version
        installer_cli='LiuKaiInstaller.exe'
        branding='shared/branding.dll'
        architectures=@($roots.Keys)
        files=@(Get-FileRows $stage)
        manifest_sha256_scope='All staged files except manifest.json itself.'
    }
    [IO.File]::WriteAllText("$stage\manifest.json", ($manifest | ConvertTo-Json -Depth 6))
    Assert-Build (-not (Test-Path -LiteralPath $output)) `
        "Output appeared during staging; refusing to overwrite: $output"
    [IO.Directory]::Move($stage, $output)
} catch {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    throw
}
Write-Output "Staged version $Version to $output"
