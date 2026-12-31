# Shared by the build and verification scripts; never part of a release payload.
$releaseFlags = & "$PSScriptRoot\windows-release-flags.ps1"
$packageBinaries = 'BoshiamyTsf.dll', 'LiuKaiLookup.exe', 'LiuKaiSettings.exe'
$packageAssets = 'dictionary.a2', 'overflow.a2', 'readings.tsv', 'recommended-codes.tsv', 'recommended-codes-source.json',
    'phonetic-candidates.tsv', 'phonetic-candidates-source.json', 'THIRD_PARTY_NOTICES.md'
# 免安裝版沿用安裝版的工具和字表，另加自己的主程式與說明。
$portableFiles = @('LiuKaiLookup.exe', 'LiuKaiSettings.exe') + @($packageAssets | Where-Object { $_ -notlike '*-source.json' })

function Assert-Build([bool]$Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
function Invoke-Native([string]$Failure, [scriptblock]$Command) {
    & $Command
    Assert-Build ($LASTEXITCODE -eq 0) $Failure
}
function Resolve-Existing([string]$Path) { (Resolve-Path -LiteralPath $Path).Path }
function Get-Sha256([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Read-Json([string]$Path) { Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json }

# Full path of an output that must not exist yet, inside an existing directory.
# Both messages may name the output as {0} and its parent as {1}.
function Resolve-NewPath([string]$Path, [string]$ExistsMessage, [string]$ParentMessage) {
    $full = [IO.Path]::GetFullPath($Path)
    $parent = Split-Path -Parent $full
    Assert-Build (-not (Test-Path -LiteralPath $full)) ($ExistsMessage -f $full, $parent)
    Assert-Build (Test-Path -LiteralPath $parent -PathType Container) ($ParentMessage -f $full, $parent)
    return $full
}

function Assert-FileRows([string]$Root, $Rows, [string]$PathMessage, [string]$ContentMessage) {
    $seen = @{}
    foreach ($row in $Rows) {
        Assert-Build ($row.path -cmatch '^(?!/)(?!.*\.\.)[A-Za-z0-9._/-]+$' -and
            -not $seen.ContainsKey($row.path)) $PathMessage
        $seen[$row.path] = $true
        $file = Get-Item -LiteralPath "$Root\$($row.path)"
        Assert-Build ((Get-Sha256 $file.FullName) -ceq $row.sha256 -and $file.Length -eq $row.bytes) `
            "$ContentMessage$($row.path)"
    }
}
function Get-FileRows([string]$Root) {
    Get-ChildItem -LiteralPath $Root -File -Recurse | Sort-Object FullName | ForEach-Object {
        [ordered]@{path=$_.FullName.Substring($Root.Length + 1).Replace('\','/')
            sha256=(Get-Sha256 $_.FullName); bytes=$_.Length}
    }
}
function Read-ReleaseManifest([string]$Root, [string]$MetadataMessage, [string]$PathMessage, [string]$ContentMessage) {
    $release = Read-Json "$Root\release-manifest.json"
    Assert-Build ($release.format -ceq 'liukai-release-v1' -and $release.architecture -ceq 'x64' -and
        $release.registration_scope -ceq 'user-and-machine-com-x64-v1') $MetadataMessage
    Assert-FileRows $Root $release.files $PathMessage $ContentMessage
    return $release
}
function Write-ReleaseManifest([string]$Root, [string]$Version) {
    $manifest = [ordered]@{format='liukai-release-v1'; architecture='x64'; version=$Version;
        registration_scope='user-and-machine-com-x64-v1'; files=@(Get-FileRows $Root)}
    [IO.File]::WriteAllText("$Root\release-manifest.json", ($manifest | ConvertTo-Json -Depth 6))
}

function Get-PeInfo([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    Assert-Build ($bytes.Length -ge 64 -and [BitConverter]::ToUInt16($bytes, 0) -eq 0x5a4d) "Not a PE image: $Path"
    $pe = [BitConverter]::ToInt32($bytes, 0x3c)
    Assert-Build ($pe -ge 0 -and $pe -le $bytes.Length - 24 -and [BitConverter]::ToInt32($bytes, $pe) -eq 0x4550) `
        "Invalid PE signature: $Path"
    $machine, $sectionCount, $optionalSize, $characteristics = 4, 6, 20, 22 |
        ForEach-Object { [BitConverter]::ToUInt16($bytes, $pe + $_) }
    $table = $pe + 24 + $optionalSize
    Assert-Build ($optionalSize -ge 20 -and $table -le $bytes.Length) "Invalid PE optional header: $Path"
    Assert-Build ($table + $sectionCount * 40 -le $bytes.Length) "Invalid PE section table: $Path"
    $magic = [BitConverter]::ToUInt16($bytes, $pe + 24)
    $sections = @(for ($at = $table; $at -lt $table + $sectionCount * 40; $at += 40) {
        [pscustomobject]@{name=[Text.Encoding]::ASCII.GetString($bytes, $at, 8).Trim([char]0)
            executable=([BitConverter]::ToUInt32($bytes, $at + 36) -band 0x20000000) -ne 0}
    })
    $architecture = switch ("{0:x4}-{1:x4}" -f $machine, $magic) { '8664-020b' { 'x64' } '014c-010b' { 'x86' } }
    [pscustomobject]@{architecture=$architecture; machine=$machine; magic=$magic; sections=$sections;
        is_dll=($characteristics -band 0x2000) -ne 0; entry_point=[BitConverter]::ToUInt32($bytes, $pe + 40)}
}
