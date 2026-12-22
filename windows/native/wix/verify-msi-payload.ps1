param([Parameter(Mandatory=$true)][string]$WixExe,
      [Parameter(Mandatory=$true)][string]$Msi,
      [Parameter(Mandatory=$true)][string]$SourceBundle,
      [Parameter(Mandatory=$true)][string]$HistoryProbe,
      [Parameter(Mandatory=$true)][string]$ActionDll,
      [Parameter(Mandatory=$true)][string]$ExtractDir)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\wix-common.ps1"
$wix = Resolve-Existing $WixExe
$msiPath = Resolve-Existing $Msi
$source = Resolve-Existing $SourceBundle
$extract = [IO.Path]::GetFullPath($ExtractDir)
Assert-Build (-not (Test-Path -LiteralPath $extract)) 'MSI extraction directory already exists.'
$manifest = Read-Json "$source\package\manifest.json"
Assert-FileRows "$source\package" $manifest.files 'Unsafe package path.' 'Source mismatch: '
$expected = Get-MsiPayload $source $HistoryProbe
[IO.Directory]::CreateDirectory($extract) | Out-Null
Invoke-Native 'MSI decompilation failed.' {
    & $wix msi decompile $msiPath -o "$extract\decompiled.wxs" -x "$extract\payload"
}
$binaries = @{UserContext=$ActionDll; LegacyHistoryProbe=$HistoryProbe
    FailureDiagnostics=$expected['collect-install-diagnostics.ps1']}
foreach ($name in $recoveryScripts.Keys) { $binaries[$name] = $expected[$recoveryScripts[$name]] }
Assert-Build (@(Get-ChildItem -LiteralPath "$extract\payload\Binary" -File).Count -eq $binaries.Count) `
    'Unexpected MSI binary resource count.'
foreach ($name in $binaries.Keys) {
    Assert-Build ((Get-Sha256 "$extract\payload\Binary\$name") -ceq (Get-Sha256 $binaries[$name])) `
        "MSI binary resource mismatch: $name"
}
$view = (New-Object -ComObject WindowsInstaller.Installer).OpenDatabase($msiPath, 0).OpenView('SELECT * FROM `File`')
$view.Execute()
$seen = @{}
while ($row = $view.Fetch()) {
    $id = $row.StringData(1)
    $name = $row.StringData(3).Split('|')[-1]
    Assert-Build ($id -cmatch '^[A-Za-z_][A-Za-z0-9_.]*$' -and $expected.ContainsKey($name) -and
        -not $seen.ContainsKey($name)) "Unexpected MSI file entry: $name"
    Assert-Build ((Get-Sha256 "$extract\payload\File\$id") -ceq (Get-Sha256 $expected[$name])) `
        "MSI payload hash mismatch: $name"
    $seen[$name] = $true
}
Assert-Build ($seen.Count -eq $expected.Count) 'MSI payload is incomplete.'
[pscustomobject]@{msi_payload_files_verified=$seen.Count; source_hashes_match=$true;
    binary_resources_verified=$binaries.Count} | ConvertTo-Json
