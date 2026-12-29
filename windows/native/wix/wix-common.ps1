# Shared by the WiX build and verification scripts; never part of a release payload.
. "$PSScriptRoot\..\build-common.ps1"
Assert-Build ($PSVersionTable.PSVersion.Major -ge 7) 'PowerShell 7 is required.'
$windowsRoot = Resolve-Existing "$PSScriptRoot\..\.."
# Recovery scripts by their MSI Binary entry; the MSI also installs each of them.
$recoveryScripts = [ordered]@{
    LegacyRecovery='recover-legacy-profile.ps1'
    LegacyRecoveryPreparedRoot='legacy-prepared-root.ps1'
    LegacyRecoveryPolicy='legacy-recovery-policy.ps1'
    LegacyRecoveryObserve='legacy-recovery-observe.ps1'
    LegacyRecoveryTransaction='legacy-recovery-transaction.ps1'
    LegacyRecoveryAdapter='legacy-recovery-adapter.ps1'
    LegacyRecoveryBackup='legacy-recovery-backup.ps1'
    LegacyRecoveryRegistry='legacy-recovery-registry.ps1'
    LegacyRecoveryOwner='legacy-owner-marker.ps1'
}

# Source of every file that the MSI installs, by its installed name.
function Get-MsiPayload([string]$SourceBundle, [string]$HistoryProbe) {
    $package = "$SourceBundle\package"
    $files = @{
        'LiuKaiRegister.exe'="$SourceBundle\LiuKaiRegister.exe"
        'package-manifest.json'="$package\manifest.json"
        'legacy-history-probe.exe'=$HistoryProbe
        'collect-install-diagnostics.ps1'="$windowsRoot\native\collect-install-diagnostics.ps1"
    }
    foreach ($name in $recoveryScripts.Values) { $files[$name] = "$PSScriptRoot\$name" }
    foreach ($row in (Read-Json "$package\manifest.json").files) {
        $name = Split-Path -Leaf $row.path
        Assert-Build (-not $files.ContainsKey($name)) 'Duplicate payload name.'
        $files[$name] = "$package\$($row.path)"
    }
    return $files
}
function Invoke-LayoutTest([string]$Msi, [string]$Failure, [string[]]$Switches) {
    $test = "$PSScriptRoot\..\tests\wix-product-layout-tests.ps1"
    Invoke-Native $Failure { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $test -Msi $Msi @Switches }
}
# Compiles the MSI custom actions, bound to the exact files in $Files.
function Build-UserContext([string]$ToolchainBin, [string]$Directory, [string]$Version, $Files,
                           [string]$OutputName, [string]$Failure) {
    $constants = [ordered]@{RuntimeVersion=$Version}
    # The historical R64 migration patch has no A2 or upgrade-view action.
    $constants.DictionarySha256 = if ($Files['dictionary.a2']) { Get-Sha256 $Files['dictionary.a2'] } else { '' }
    # Prior releases own dictionary.tsv permanently. Never queue deletion
    # for a name that a reinstall of one of those versions can use.
    $constants.TransientTable = if ($Version -cmatch '^[0-9]+\.[0-9]+\.[0-9]+$' -and
        [version]$Version -gt [version]'0.1.6') { 'yes' } else { 'no' }
    $bound = [ordered]@{ManifestSha256='package-manifest.json'; HelperSha256='LiuKaiInstaller.exe';
        TsfSha256='BoshiamyTsf.dll'; SettingsSha256='LiuKaiSettings.exe'; BrandingSha256='branding.dll';
        DiagnosticsSha256='collect-install-diagnostics.ps1'; HistorySha256='legacy-history-probe.exe'}
    foreach ($name in $bound.Keys) { $constants[$name] = Get-Sha256 $Files[$bound[$name]] }
    $support = @($recoveryScripts.Values) + 'legacy-history-probe.exe' + 'collect-install-diagnostics.ps1' |
        ForEach-Object { "support/$_=$(Get-Sha256 $Files[$_])" }
    $constants.RecoveryProof = "LiuKaiRegister.exe=$(Get-Sha256 $Files['LiuKaiRegister.exe']);$($support -join ';')"
    $lines = $constants.Keys | ForEach-Object { "inline constexpr char kWix$_[] = `"$($constants[$_])`";" }
    [IO.File]::WriteAllLines("$Directory\wix-binding.hpp", @('#pragma once') + $lines)
    Invoke-Native $Failure {
        & "$ToolchainBin\g++.exe" @releaseFlags -shared "-I$Directory" "$PSScriptRoot\user-context.cpp" `
            "$PSScriptRoot\registration-action.cpp" -lmsi -lole32 -loleaut32 -luuid -ladvapi32 -lbcrypt -lshlwapi `
            -lshell32 -lwtsapi32 -o "$Directory\$OutputName"
    }
}
