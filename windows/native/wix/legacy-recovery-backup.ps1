# Filesystem portion of the legacy recovery receipt, and the helpers it shares
# with the other recovery scripts. The caller is responsible for placing Root in
# a trusted, non-reparse user-owned directory and holding lifecycle locks. This
# file never touches the registry.
function Get-LegacyFileHash([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Get-LegacyTextHash([string]$Text) {
    $stream = [IO.MemoryStream]::new([Text.Encoding]::UTF8.GetBytes($Text))
    (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Read-LegacyJson([string]$Path) { Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json }
function Test-LegacyPlainItem([string]$Path, [bool]$Directory) {
    $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop
    $item.PSIsContainer -eq $Directory -and -not ($item.Attributes -band 'ReparsePoint')
}
function Assert-LegacyDirectoryChain([string]$Path, [string]$TypeMessage, [string]$LinkMessage) {
    $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop
    if (-not $item.PSIsContainer) { throw $TypeMessage }
    while ($item) {
        if ($item.Attributes -band 'ReparsePoint') { throw $LinkMessage }
        $parent = [IO.Directory]::GetParent($item.FullName)
        $item = if ($parent) { Get-Item -LiteralPath $parent.FullName -Force -ErrorAction Stop }
    }
}
function Write-LegacyDurableFile([string]$Path, [string]$Text) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Text)
    $stream = [IO.File]::Open($Path, 'CreateNew', 'Write', 'None')
    try {
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush($true)
    } finally { $stream.Dispose() }
}

function New-LegacyRecoveryBackup {
    param([Parameter(Mandatory=$true)][string]$Root,
          [Parameter(Mandatory=$true)]$Snapshot,
          [Parameter(Mandatory=$true)][string]$Fingerprint)
    if ($Fingerprint -cnotmatch '^[0-9a-f]{64}$') { throw 'Invalid snapshot fingerprint.' }
    $rootPath = [IO.Path]::GetFullPath($Root)
    Assert-LegacyDirectoryChain $rootPath 'Backup root must be an existing normal directory.' `
        'Backup path contains a reparse point.'
    $json = [ordered]@{format='liukai-legacy-recovery-v1'; state='prepared'; fingerprint=$Fingerprint
        created_utc=[DateTime]::UtcNow.ToString('o'); snapshot=$Snapshot} | ConvertTo-Json -Depth 20 -Compress
    $digest = Get-LegacyTextHash $json
    $path = Join-Path $rootPath "$([Guid]::NewGuid().ToString('N'))-$digest.json"
    Write-LegacyDurableFile $path $json
    if ((Get-LegacyFileHash $path) -cne $digest) { throw "Backup readback mismatch; preserve $path" }
    return [pscustomobject]@{Path=$path; Sha256=$digest; Fingerprint=$Fingerprint}
}
function Test-LegacyRecoveryBackup {
    param([Parameter(Mandatory=$true)]$Receipt)
    try {
        if ($Receipt.Sha256 -cnotmatch '^[0-9a-f]{64}$' -or $Receipt.Fingerprint -cnotmatch '^[0-9a-f]{64}$' -or
            -not (Test-LegacyPlainItem $Receipt.Path $false) -or
            (Get-LegacyFileHash $Receipt.Path) -cne $Receipt.Sha256) { return $false }
        $record = Read-LegacyJson $Receipt.Path
        return $record.format -ceq 'liukai-legacy-recovery-v1' -and $record.state -ceq 'prepared' -and
            $record.fingerprint -ceq $Receipt.Fingerprint
    } catch { return $false }
}
