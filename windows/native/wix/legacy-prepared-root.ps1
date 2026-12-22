# Verify a newly authored MSI root without adopting any pre-existing or foreign
# files. All paths are inspected without following reparse points. Callers must
# have checked that the root was absent before Windows Installer created it.
. "$PSScriptRoot\legacy-recovery-backup.ps1"
function Assert-PreparedMsiRoot {
    param([Parameter(Mandatory=$true)][string]$Root, [Parameter(Mandatory=$true)][string]$Version,
          [Parameter(Mandatory=$true)][string]$ManifestSha256, [Parameter(Mandatory=$true)][hashtable]$ExtraHashes)
    $rootPath = [IO.Path]::GetFullPath($Root).TrimEnd('\')
    if ($Version -cnotmatch '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$' -or
        $ManifestSha256 -cnotmatch '^[0-9a-f]{64}$') { throw 'Invalid prepared MSI identity.' }
    if (-not (Test-LegacyPlainItem $rootPath $true)) { throw 'Prepared MSI root is not a plain directory.' }
    foreach ($directory in "$rootPath\versions", "$rootPath\versions\$Version") {
        if (-not (Test-LegacyPlainItem $directory $true)) {
            throw 'Prepared MSI manifest path contains a reparse point.'
        }
    }
    $manifest = "$rootPath\versions\$Version\package-manifest.json"
    if (-not (Test-LegacyPlainItem $manifest $false) -or (Get-LegacyFileHash $manifest) -cne $ManifestSha256) {
        throw 'Prepared MSI manifest mismatch.'
    }
    $document = Read-LegacyJson $manifest
    if ($document.format -cne 'liukai-windows-package-v1' -or $document.version -cne $Version -or
        @($document.architectures).Count -ne 1 -or $document.architectures[0] -cne 'x64') {
        throw 'Prepared MSI manifest identity mismatch.'
    }
    $expected = @{"versions/$Version/package-manifest.json"=$ManifestSha256}
    function Add-ExpectedFile([string]$Relative, [string]$Hash, [string]$Message) {
        if ($Relative -cnotmatch '^(?!/)(?!.*\.\.)[A-Za-z0-9._/-]+$' -or $Hash -cnotmatch '^[0-9a-f]{64}$' -or
            $expected.ContainsKey($Relative)) { throw $Message }
        $expected[$Relative] = $Hash
    }
    foreach ($row in @($document.files)) {
        Add-ExpectedFile $row.path $row.sha256 'Invalid prepared MSI manifest entry.'
    }
    foreach ($relative in $ExtraHashes.Keys) {
        Add-ExpectedFile $relative $ExtraHashes[$relative] 'Invalid MSI support identity.'
    }
    # Every verified file leaves the table, so that nothing can match twice.
    $pending = New-Object 'System.Collections.Generic.Stack[string]'
    $pending.Push($rootPath)
    while ($pending.Count) {
        foreach ($item in @(Get-ChildItem -LiteralPath $pending.Pop() -Force -ErrorAction Stop)) {
            if ($item.Attributes -band 'ReparsePoint') { throw 'Prepared MSI contains a reparse point.' }
            $relative = $item.FullName.Substring($rootPath.Length + 1).Replace('\','/')
            if ($item.PSIsContainer) {
                if (-not ($expected.Keys | Where-Object { $_.StartsWith("$relative/", 'OrdinalIgnoreCase') })) {
                    throw "Unexpected MSI directory: $relative"
                }
                $pending.Push($item.FullName)
                continue
            }
            if ((Get-LegacyFileHash $item.FullName) -cne $expected[$relative]) {
                throw "Unexpected or changed MSI file: $relative"
            }
            $expected.Remove($relative)
        }
    }
    if ($expected.Count) { throw 'Prepared MSI file set is incomplete.' }
    return $true
}

# Decode the build-pinned hashes passed by the MSI custom action. Requiring the
# complete fixed set prevents a caller from omitting a support file from proof.
function ConvertFrom-PreparedMsiExtraHashes {
    param([Parameter(Mandatory=$true)][string]$Value)
    $names = 'LiuKaiRegister.exe', 'support/recover-legacy-profile.ps1', 'support/legacy-prepared-root.ps1',
        'support/legacy-recovery-policy.ps1', 'support/legacy-recovery-observe.ps1',
        'support/legacy-recovery-transaction.ps1', 'support/legacy-recovery-adapter.ps1',
        'support/legacy-recovery-backup.ps1', 'support/legacy-recovery-registry.ps1',
        'support/legacy-owner-marker.ps1', 'support/legacy-history-probe.exe',
        'support/collect-install-diagnostics.ps1'
    $hashes = @{}
    foreach ($row in $Value.Split(';')) {
        if ($row -cnotmatch '^([^=]+)=([0-9a-f]{64})$' -or $Matches[1] -cnotin $names -or
            $hashes.ContainsKey($Matches[1])) { throw 'Invalid MSI support proof.' }
        $hashes[$Matches[1]] = $Matches[2]
    }
    if ($hashes.Count -ne $names.Count) { throw 'MSI support proof is incomplete.' }
    return $hashes
}
