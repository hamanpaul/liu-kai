param(
    [Parameter(Mandatory=$true)][string]$OutputDll,
    [ValidateSet('x64','x86')][string]$Architecture = 'x64',
    [string]$Compiler = '',
    [string]$ResourceCompiler = ''
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build-common.ps1"
$prefix, $expectedTarget, $format, $outputFormat = if ($Architecture -eq 'x86') {
    'mingw32', 'i686-w64-mingw32', 'pe-i386', 'pei-i386'
} else { 'mingw64', 'x86_64-w64-mingw32', 'pe-x86-64', 'pei-x86-64' }
$Compiler = Resolve-Existing $(if ($Compiler) { $Compiler } else { "C:\msys64\$prefix\bin\g++.exe" })
$bin = Split-Path -Parent $Compiler
$ResourceCompiler = Resolve-Existing $(if ($ResourceCompiler) { $ResourceCompiler } else { "$bin\windres.exe" })
$linker = Resolve-Existing "$bin\ld.exe"
$output = Resolve-NewPath $OutputDll 'Output already exists: {0}' 'Output parent does not exist: {1}'
$target = (& $Compiler -dumpmachine | Out-String).Trim()
Assert-Build ($LASTEXITCODE -eq 0 -and $target -eq $expectedTarget) `
    "Compiler target '$target' does not match $Architecture"
$assets = "$PSScriptRoot\..\assets"
$hashes = @{}
foreach ($source in $PSCommandPath, "$PSScriptRoot\package\branding.rc", "$PSScriptRoot\package\display_name.rc",
    "$assets\liukai.ico") { $hashes[$source] = Get-Sha256 $source }
$temp = Join-Path ([IO.Path]::GetTempPath()) "liu-kai-branding-$([Guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $temp | Out-Null
$previousPath = $env:PATH
try {
    $env:PATH = "$bin;$previousPath"
    Invoke-Native 'windres failed to compile branding icon resource' {
        & $ResourceCompiler -I $assets "$PSScriptRoot\package\branding.rc" -O coff -F $format -o "$temp\branding.o"
    }
    @"
OUTPUT_FORMAT($outputFormat)
SECTIONS
{
  . = SIZEOF_HEADERS;
  . = ALIGN(__section_alignment__);
  .rsrc __image_base__ + __section_alignment__ : ALIGN(4)
  {
    KEEP (*(.rsrc))
    KEEP (*(.rsrc`$*))
  }
  /DISCARD/ : { *(*) }
}
"@ | Set-Content -LiteralPath "$temp\resource-only.ld" -Encoding ascii
    $built = "$temp\branding.dll"
    Invoke-Native 'GNU ld failed to link resource-only branding DLL' {
        & $linker -dll --subsystem windows -e 0 -s "$temp\branding.o" -o $built -T "$temp\resource-only.ld"
    }
    $info = Get-PeInfo $built
    Assert-Build ($info.architecture -eq $Architecture -and $info.is_dll -and $info.entry_point -eq 0 -and
        $info.sections.Count -eq 1) `
        'Branding output is not a zero-entrypoint, single-section DLL PE for the requested architecture'
    Assert-Build ($info.sections[0].name -eq '.rsrc' -and -not $info.sections[0].executable) `
        'Branding output contains code or non-resource sections'
    foreach ($source in $hashes.Keys) {
        Assert-Build ((Get-Sha256 $source) -eq $hashes[$source]) "Branding source changed during build: $source"
    }
    [IO.File]::Move($built, $output)
} finally {
    $env:PATH = $previousPath
    Remove-Item -LiteralPath $temp -Recurse -Force
}
