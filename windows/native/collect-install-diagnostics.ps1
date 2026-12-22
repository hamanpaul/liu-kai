# Read-only collection: never runs the installer or changes registration.
# Run from the Windows account that attempted installation.
param(
    [string]$OutputDirectory = (Get-Location).Path,
    [string]$InstallRoot,
    [string]$InstallerPath,
    [string]$MsiLog,
    [string]$BundleLog,
    [string]$FailureStage,
    [string]$FailureHResult
)
$ErrorActionPreference = 'Stop'
$issues = [Collections.Generic.List[string]]::new()
$inventory = [Collections.Generic.List[object]]::new()
if (-not $InstallRoot) {
    $programs = if ($env:ProgramW6432) { $env:ProgramW6432 } else { $env:ProgramFiles }
    $InstallRoot = "$programs\LiuKai"
}
$InstallRoot = [IO.Path]::GetFullPath($InstallRoot)
$output = (Resolve-Path -LiteralPath $OutputDirectory).Path
$stamp = [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ')
$report = Join-Path $output "WuGai-diagnostics-$stamp-$([Guid]::NewGuid().ToString('N').Substring(0,8))"
[IO.Directory]::CreateDirectory($report) | Out-Null

function Write-Json($Value, [string]$RelativePath) {
    [IO.File]::WriteAllText("$report\$RelativePath", (ConvertTo-Json -InputObject $Value -Depth 16))
}
function Get-Sha256([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
# Newest matching files, or with -Folder the newest matching real directories.
function Get-Newest([string]$Directory, [string]$Pattern, [int]$Count, [switch]$Folder) {
    if (-not (Test-Path -LiteralPath $Directory -PathType Container)) { return }
    Get-ChildItem -LiteralPath $Directory -File:(-not $Folder) -Directory:$Folder |
        Where-Object { $_.Name -match $Pattern -and -not ($Folder -and $_.Attributes -band 'ReparsePoint') } |
        Sort-Object LastWriteTimeUtc -Descending | Select-Object -First $Count
}
function Copy-Evidence([string]$Source, [string]$RelativePath) {
    try {
        if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) { return }
        $item = Get-Item -LiteralPath $Source
        if ($item.Attributes -band 'ReparsePoint' -or $item.Length -gt 8MB) {
            throw 'Skipped reparse point or file larger than 8 MB.'
        }
        $destination = "$report\$RelativePath"
        [IO.Directory]::CreateDirectory((Split-Path -Parent $destination)) | Out-Null
        Copy-Item -LiteralPath $Source -Destination $destination
        $inventory.Add([pscustomobject]@{source=$Source; copy=$RelativePath; bytes=$item.Length;
            sha256=(Get-Sha256 $destination)})
    } catch { $issues.Add("$Source : $($_.Exception.Message)") }
}
function File-Identity([string]$Path) {
    try {
        if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return }
        $item = Get-Item -LiteralPath $Path
        $signature = Get-AuthenticodeSignature -LiteralPath $Path
        [pscustomobject]@{path=$Path; bytes=$item.Length; modified_utc=$item.LastWriteTimeUtc.ToString('o');
            sha256=(Get-Sha256 $Path); file_version=$item.VersionInfo.FileVersion;
            product_version=$item.VersionInfo.ProductVersion; signature_status=$signature.Status.ToString();
            signer=$signature.SignerCertificate.Subject}
    } catch { $issues.Add("$Path : $($_.Exception.Message)") }
}

$osKey = Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
Write-Json ([ordered]@{format='wugai-install-diagnostics-v1'; collected_utc=[DateTime]::UtcNow.ToString('o');
    install_root=$InstallRoot; os_build=$osKey.CurrentBuildNumber; os_revision=$osKey.UBR;
    os_display_version=$osKey.DisplayVersion; os_64bit=[Environment]::Is64BitOperatingSystem;
    process_64bit=[Environment]::Is64BitProcess; powershell=$PSVersionTable.PSVersion.ToString();
    elevated=$principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator);
    note='Only WuGai installer evidence was read. No installer, repair, or registry write was executed.'}) `
    'environment.json'

Get-Newest "$env:LOCALAPPDATA\LiuKai\installer-logs" '\.log$' 10 |
    ForEach-Object { Copy-Evidence $_.FullName "logs\$($_.Name)" }
# WiX supplies explicit logs for the transaction that failed. Treat log paths
# as data and copy only the specified files, under fixed names in the archive.
foreach ($log in @($MsiLog, 'wix-msi', 'MSI'), @($BundleLog, 'wix-bundle', 'Burn')) {
    $path, $name, $kind = $log
    if (-not $path) { continue }
    if (Test-Path -LiteralPath $path -PathType Leaf) { Copy-Evidence ([IO.Path]::GetFullPath($path)) "logs\$name.log" }
    else { $issues.Add("Specified $kind log was unavailable.") }
}
Copy-Evidence "$InstallRoot\.liukai-install-state" 'installed\install-state.txt'
Copy-Evidence "$InstallRoot\manifest.json" 'installed\manifest.json'
$identities = @(
    File-Identity "$InstallRoot\LiuKaiInstaller.exe"
    File-Identity "$InstallRoot\shared\branding.dll"
    if ($InstallerPath) { File-Identity ([IO.Path]::GetFullPath($InstallerPath)) }
    else {
        Get-Newest "$env:USERPROFILE\Downloads" '^WuGai-.*-Setup.*\.exe$' 5 |
            ForEach-Object { File-Identity $_.FullName }
    }
    foreach ($setup in Get-Newest ([IO.Path]::GetTempPath()) '^LiuKai-Setup-' 5 -Folder) {
        Copy-Evidence "$($setup.FullName)\release-manifest.json" "bundles\$($setup.Name)\release-manifest.json"
        Copy-Evidence "$($setup.FullName)\package\manifest.json" "bundles\$($setup.Name)\package-manifest.json"
        File-Identity "$($setup.FullName)\package\LiuKaiInstaller.exe"
    }
)
Write-Json $identities 'file-identities.json'

# Only this product's machine-COM transaction directories, never the whole Program Files tree.
$ledger = "$(Split-Path -Parent $InstallRoot)\.liukai-installer-ledger-machine-com-x64\LiuKai-TSF-v1"
foreach ($transaction in Get-Newest $ledger '^[0-9a-f]{32}$' 32 -Folder) {
    foreach ($file in 'transaction.journal', 'transaction.snapshot', 'terminal-compensation.journal',
        'terminal-registration-compensation.journal') {
        Copy-Evidence "$($transaction.FullName)\$file" "transactions\$($transaction.Name)\$file"
    }
}

# Selected product keys only; preserve the value types and raw binary marker bytes.
$clsid = '{5D7C4291-2B34-4CE8-8A11-39627105C42E}'
$keys = "Software\Classes\CLSID\$clsid", "Software\Classes\CLSID\$clsid\InprocServer32",
    "Software\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000404\{7254A21F-6EB1-4217-A42C-C27301175D90}",
    "Software\LiuKai\Installer\$clsid\Profile", "Software\LiuKai\Installer\$clsid\KeyboardCategory",
    "Software\LiuKai\Installer\$clsid\SystemTrayCategory", "Software\LiuKai\Installer\$clsid\UIElementCategory"
function Read-RegistryKey([string]$Hive, [string]$View, [string]$Path) {
    try {
        $key = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, $View).OpenSubKey($Path, $false)
        $values = @(if ($key) {
            foreach ($name in $key.GetValueNames()) {
                $value = $key.GetValue($name, $null, 'DoNotExpandEnvironmentNames')
                if ($value -is [byte[]]) { $value = [Convert]::ToBase64String($value) }
                [pscustomobject]@{name=$name; kind=$key.GetValueKind($name).ToString(); value=$value}
            }
        })
        [pscustomobject]@{hive=$Hive; view=$View; path=$Path; present=($null -ne $key); values=$values}
    } catch { $issues.Add("Registry $Hive/$View/$Path : $($_.Exception.Message)") }
}
$registry = @(foreach ($hive in 'CurrentUser', 'LocalMachine') {
    foreach ($view in 'Registry64', 'Registry32') {
        foreach ($path in $keys) { Read-RegistryKey $hive $view $path }
    }
})
Write-Json $registry 'registry.json'

# Relevant Defender detection/action events only. Lack of events is not a malware verdict.
try {
    $eventErrors = @()
    $events = @(Get-WinEvent -FilterHashtable @{LogName='Microsoft-Windows-Windows Defender/Operational';
        Id=1116,1117; StartTime=(Get-Date).AddDays(-2)} -MaxEvents 200 -ErrorAction SilentlyContinue `
        -ErrorVariable eventErrors | Where-Object { $_.Message -match 'WuGai|LiuKai|BoshiamyTsf' } | ForEach-Object {
            [pscustomobject]@{time_utc=$_.TimeCreated.ToUniversalTime().ToString('o'); id=$_.Id; message=$_.Message}
        })
    foreach ($eventError in $eventErrors | Where-Object FullyQualifiedErrorId -notmatch '^NoMatchingEventsFound') {
        $issues.Add("Defender events: $eventError")
    }
    Write-Json $events 'defender-events.json'
} catch { $issues.Add("Defender events: $($_.Exception.Message)") }
Write-Json $inventory 'evidence-files.json'
# Summarize observed lifecycle results without claiming an unproven root cause.
function Format-HResult($Value) {
    if ($null -eq $Value) { return $null }
    try { return ('0x{0:X8}' -f [uint32]([int64]$Value -band [int64]4294967295)) } catch { return $null }
}
$observations = @(foreach ($file in Get-Newest "$report\logs" '\.log$' 99 | Sort-Object Name) {
    foreach ($line in Get-Content -LiteralPath $file.FullName -Encoding UTF8) {
        if (-not $line.TrimStart().StartsWith('{')) { continue }
        try { $entry = $line | ConvertFrom-Json } catch { continue }
        if ($entry.kind -cne 'windows-installer-lifecycle') { continue }
        [pscustomobject]@{log=$file.Name; scope=$entry.scope; operation=$entry.operation; cleanup=$entry.cleanup;
            readback=$entry.readback; operation_hex=(Format-HResult $entry.operation);
            cleanup_hex=(Format-HResult $entry.cleanup)}
    }
})
$registrationFailures = [Collections.Generic.List[object]]::new()
$actionFailures = [Collections.Generic.List[object]]::new()
if ($FailureStage -or $FailureHResult) {
    if ($FailureStage -cnotmatch '^[A-Za-z0-9-]+$' -or $FailureHResult -cnotmatch '^[0-9]{1,10}$') {
        $issues.Add('Invalid explicit failure information.')
    } else {
        $registrationFailures.Add([pscustomobject]@{stage=$FailureStage; hresult=(Format-HResult $FailureHResult)})
    }
}
if (Test-Path -LiteralPath "$report\logs\wix-msi.log" -PathType Leaf) {
    switch -Regex (Get-Content -LiteralPath "$report\logs\wix-msi.log") {
        'LiuKai registration: ([A-Za-z0-9-]+) HRESULT=([0-9]+)' {
            $registrationFailures.Add([pscustomobject]@{stage=$Matches[1]; hresult=(Format-HResult $Matches[2])})
        }
        'CustomAction ([A-Za-z0-9_]+) returned actual error code ([0-9]+)' {
            $actionFailures.Add([pscustomobject]@{action=$Matches[1]; error_code=[uint32]$Matches[2]})
        }
    }
}
Write-Json $issues 'collection-issues.json'
Write-Json ([ordered]@{format='wugai-diagnostics-summary-v1'; lifecycle_observations=$observations;
    transaction_evidence_files=@($inventory | Where-Object copy -match '^transactions\\').Count;
    wix_registration_failures=$registrationFailures; wix_action_failures=$actionFailures;
    collection_issue_count=$issues.Count;
    note='Observed results only; absent evidence or an error code does not establish a root cause.'}) 'diagnosis.json'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = "$report.zip"
[IO.Compression.ZipFile]::CreateFromDirectory($report, $archive, 'Optimal', $false)
Write-Output "Diagnostic archive: $archive"
Write-Output 'Upload the ZIP from the computer where installation failed. Keep the original transaction files in place.'
if ($issues.Count -gt 0) { Write-Output "Collection notes: $($issues.Count). See collection-issues.json in the ZIP." }
