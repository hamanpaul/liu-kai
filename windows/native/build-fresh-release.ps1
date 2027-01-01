param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][string]$OutputDir,
    [Parameter(Mandatory=$true)][string]$SetupName,
    [string]$SourceCommit
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\build-common.ps1"
$repo = Resolve-Existing "$PSScriptRoot\.."
Assert-Build (-not [string]::IsNullOrWhiteSpace($env:LIUKAI_A2_BASE)) 'Set LIUKAI_A2_BASE to the verified A2 index.'
$base = Resolve-Existing $env:LIUKAI_A2_BASE
$overflow = Resolve-Existing (Join-Path (Split-Path -Parent $base) 'overflow.a2')
$bin = Resolve-Existing $ToolchainBin
$compiler = Resolve-Existing "$bin\g++.exe"
$windres = Resolve-Existing "$bin\windres.exe"
$output, $work = $OutputDir, "$OutputDir.build" | ForEach-Object {
    Resolve-NewPath $_ 'Output or build directory already exists.' 'Output parent does not exist.'
}
Assert-Build ($Version -match '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$') 'Invalid package version.'
Assert-Build ($SetupName -match '^WuGai-[A-Za-z0-9._-]+-x64-Setup\.exe$') 'Invalid setup name.'
if (-not $SourceCommit) { $SourceCommit = (& git -C $repo rev-parse HEAD | Out-String).Trim() }
Assert-Build ($SourceCommit -cmatch '^[0-9a-f]{40}$') 'A full source commit is required for versioned builds.'
function Invoke-Compiler([string]$Output, [string]$Failure, [string[]]$Arguments) {
    Invoke-Native $Failure { & $compiler @releaseFlags -I "$work\build-info" -municode @Arguments -o $Output }
}
$oldPath = $env:PATH
try {
    $env:PATH = "$bin;$oldPath"
    $target = (& $compiler @releaseFlags -dumpmachine | Out-String).Trim()
    Assert-Build ($LASTEXITCODE -eq 0 -and $target -ceq 'x86_64-w64-mingw32') `
        'A working x64 MinGW toolchain is required.'
    $x64 = "$work\x64"
    $seed = "$work\seed"
    foreach ($directory in $x64, $seed, "$work\build-info") { [IO.Directory]::CreateDirectory($directory) | Out-Null }
    [IO.File]::WriteAllText("$work\build-info\liukai_build_info.generated.hpp", "#pragma once`n" +
        "#define LIUKAI_PRODUCT_VERSION `"$Version`"`n#define LIUKAI_SOURCE_COMMIT `"$SourceCommit`"`n")
    $resource = "$work\resources.o"
    Invoke-Native 'TSF resource compilation failed.' {
        & $windres -I "$repo\assets" "$PSScriptRoot\tsf\resources.rc" -O coff -F pe-x86-64 -o $resource
    }
    # 規則對照報告只內嵌進設定程式；安裝版與免安裝版用的是同一個 LiuKaiSettings.exe。
    $ruleReport = "$work\rule_report.o"
    Invoke-Native 'Rule report resource compilation failed.' {
        & $windres -I "$repo\..\shared\decoder" "$PSScriptRoot\tools\rule_report.rc" -O coff -F pe-x86-64 -o $ruleReport
    }
    # Hosts load this DLL into every process and call it for every key.
    Invoke-Compiler "$x64\BoshiamyTsf.dll" 'TSF DLL compilation failed.' '-O2', '-shared',
        "$PSScriptRoot\tsf\service.cpp", "$PSScriptRoot\tsf\service.def", $resource,
        '-lole32', '-loleaut32', '-luuid', '-lgdi32', '-ladvapi32', '-lbcrypt'
    $toolLibraries = '-lcomdlg32', '-lcomctl32', '-lshell32', '-lgdi32', '-ladvapi32', '-lbcrypt'
    Invoke-Compiler "$x64\LiuKaiLookup.exe" 'Compilation failed: LiuKaiLookup.exe' (
        @('-mwindows', "$PSScriptRoot\tools\lookup_main.cpp", $resource) + $toolLibraries)
    Invoke-Compiler "$x64\LiuKaiSettings.exe" 'Compilation failed: LiuKaiSettings.exe' (
        @('-mwindows', "$PSScriptRoot\tools\settings_main.cpp", $resource, $ruleReport) + $toolLibraries + '-lmsctfmonitor')
    $cli = "$work\LiuKaiInstaller.exe"
    Invoke-Compiler $cli 'Installer CLI compilation failed.' "$PSScriptRoot\installer\lifecycle_main.cpp",
        '-lole32', '-loleaut32', '-luuid', '-ladvapi32', '-lbcrypt', '-lshlwapi'
    Invoke-Compiler "$seed\LiuKaiRegister.exe" 'Registration tool compilation failed.' `
        "$PSScriptRoot\tools\register_main.cpp", '-lole32', '-loleaut32', '-luuid', '-ladvapi32'
    $branding = "$work\branding.dll"
    & "$PSScriptRoot\build-branding.ps1" -Architecture x64 -Compiler $compiler -ResourceCompiler $windres `
        -OutputDll $branding
    Invoke-Native 'A2 compilation failed.' {
        & python -I -S -B -X utf8 "$repo\..\shared\decoder\compile_index.py" product $base "$x64\dictionary.a2" --overflow $overflow
    }
    Invoke-Native 'Third-party notices generation failed.' {
        & python -I -S -B -X utf8 "$repo\..\shared\decoder\engine\build_notices.py" --windows-installer --commit $SourceCommit --output "$x64\THIRD_PARTY_NOTICES.md"
    }
    foreach ($name in $packageAssets) {
        if ($name -notin 'dictionary.a2', 'overflow.a2', 'THIRD_PARTY_NOTICES.md') { Copy-Item -LiteralPath "$repo\assets\$name" -Destination $x64 }
    }
    & "$PSScriptRoot\package-windows.ps1" -X64Only -X64BuildDir $x64 -CLI64Path $cli -BrandingDLLPath $branding `
        -AssetDir $x64 -Version $Version -OutputDir "$seed\package"
    Write-ReleaseManifest $seed $Version
    & "$PSScriptRoot\build-release.ps1" -SourceBundle $seed -InstallerCLI $cli -X64BuildDir $x64 -Version $Version `
        -OutputDir $output -SetupName $SetupName
    $portable = "$work\portable\liu-kai-$Version-portable"
    [IO.Directory]::CreateDirectory($portable) | Out-Null
    # Every key on the desktop waits for this program.
    Invoke-Compiler "$portable\LiuKaiPortable.exe" 'Compilation failed: LiuKaiPortable.exe' '-O2', '-mwindows',
        "$PSScriptRoot\portable\main.cpp", $resource,
        '-lole32', '-loleaut32', '-luuid', '-loleacc', '-lgdi32', '-ladvapi32', '-lshell32'
    foreach ($name in $portableFiles) { Copy-Item -LiteralPath "$x64\$name" -Destination $portable }
    Copy-Item -LiteralPath "$PSScriptRoot\portable\README.txt" -Destination $portable
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory("$work\portable", "$output\liu-kai-windows-$Version-x64-portable.zip")
} finally { $env:PATH = $oldPath }
