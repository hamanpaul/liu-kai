param(
    [Parameter(Mandatory=$true)][string]$ToolchainBin,
    [Parameter(Mandatory=$true)][string]$OutputFile
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\build-common.ps1"
$bin = Resolve-Existing $ToolchainBin
$sdk = "$PSScriptRoot\sdk"
$manifest = Read-Json "$sdk\SOURCE.json"
$allowed = @{
    'BootstrapperApplicationTypes.h'='db0f123723e240c9d4f925d29b6441016d605576abf1b91bd306ff7ab67cdc1a'
    'BootstrapperEngineTypes.h'='1ca0c9267c89eb8611cc31af6b9894e8873e48c80585bc8e826d7c821f1a06c5'
    'BAFunctions.h'='658ea9f8a6a387f8188e94bb3f439d1c2cd06c5b988f95277644b9f7063c49a6'
    'IBootstrapperEngine.h'='8a136b220af601cd200c4eb601d463991e9f5864ddcdc58b79b509c9ab8c7932'
}
Assert-Build ($manifest.repository -ceq 'wixtoolset/wix' -and $manifest.tag -ceq 'v6.0.2' -and
    @($manifest.files).Count -eq 4) 'Unexpected WiX BAFunctions SDK manifest.'
Assert-Build (-not (Compare-Object @($allowed.Keys) @($manifest.files.name))) `
    'Unexpected or unsafe WiX BAFunctions SDK header name.'
foreach ($row in $manifest.files) {
    Assert-Build ($row.sha256 -eq $allowed[$row.name] -and (Get-Sha256 "$sdk\$($row.name)") -ceq $allowed[$row.name]) `
        "WiX BAFunctions SDK hash mismatch: $($row.name)"
}
$output = Resolve-NewPath $OutputFile 'Guard DLL output already exists.' 'Guard DLL output parent must already exist.'
$oldPath = $env:PATH
try {
    $env:PATH = "$bin;$oldPath"
    # Match the existing MSI action DLL: no external MinGW runtime DLLs.
    Invoke-Native 'Installer guard DLL compilation failed.' {
        & "$bin\g++.exe" @releaseFlags -shared '-Wl,--no-insert-timestamp' '-Wl,--exclude-all-symbols' "-I$sdk" `
            "$PSScriptRoot\installer-bafunctions.cpp" -ladvapi32 -luser32 -lbcrypt -lcomdlg32 -o $output
    }
} finally { $env:PATH = $oldPath }
