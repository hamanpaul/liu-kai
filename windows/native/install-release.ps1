param(
    [Parameter(Mandatory=$true)][string]$BundleRoot,
    [switch]$Execute,
    [string]$ExpectedUserSid = '',
    [string]$SetupPath = ''
)
$ErrorActionPreference = 'Stop'
$releaseMutex = $null
$releaseLockHeld = $false
try {
    $bundle = (Resolve-Path -LiteralPath $BundleRoot).Path
    $release = Get-Content -LiteralPath "$bundle\release-manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($release.format -cne 'liukai-release-v1' -or $release.architecture -cne 'x64' -or
        $release.registration_scope -cne 'user-and-machine-com-x64-v1') { throw 'Invalid x64 release.' }
    foreach ($row in $release.files) {
        if ($row.path -notmatch '^(?!/)(?!.*\.\.)[A-Za-z0-9._/-]+$') { throw 'Invalid release path.' }
        $actual = Get-FileHash -LiteralPath "$bundle\$($row.path)" -Algorithm SHA256
        if ($actual.Hash.ToLowerInvariant() -cne $row.sha256) { throw "Release hash mismatch: $($row.path)" }
    }
    $releaseMutex = [Threading.Mutex]::new($false, 'Global\WuGai-ReleaseLifecycle-v1')
    try { $releaseLockHeld = $releaseMutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $releaseLockHeld = $true }
    if (-not $releaseLockHeld) { throw 'Another WuGai installation or removal is in progress.' }
    $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    $sid = $principal.Identity.User.Value
    if ($ExpectedUserSid -and $sid -cne $ExpectedUserSid) { throw 'Windows account changed during elevation.' }
    $root = "$env:ProgramFiles\LiuKai"
    $devRoot = "$env:ProgramFiles\LiuKaiDev-$sid\Managed"
    $comKey = 'Registry::HKEY_CURRENT_USER\SOFTWARE\Classes\CLSID\{5D7C4291-2B34-4CE8-8A11-39627105C42E}\InprocServer32'
    if (Test-Path -LiteralPath $comKey) {
        $current = [string](Get-Item -LiteralPath $comKey).GetValue('')
        if ($current.StartsWith("$devRoot\versions\", 'OrdinalIgnoreCase')) { $root = $devRoot }
        elseif (-not $current.StartsWith("$root\versions\", 'OrdinalIgnoreCase')) {
            throw 'Existing development registration needs an explicit migration; it will not be overwritten.'
        }
    }
    $package = "$bundle\package"
    $packageManifest = Get-Content -LiteralPath "$package\manifest.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    $dll = "$root\versions\$($packageManifest.version)\x64\BoshiamyTsf.dll"
    $tool = "$bundle\LiuKaiRegister.exe"
    $deploy = @{PackageRoot=$package; InstallRoot=$root; ExpectedUserSid=$sid; MachineComX64=$true}
    if (-not $Execute) {
        & "$bundle\package-install-windows.ps1" @deploy
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        [pscustomobject]@{phase='modern-host-registration'; registration_scope=$release.registration_scope;
            tool=$tool; dll=$dll; executed=$false} | ConvertTo-Json
        exit 0
    }
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Run the installer as administrator using the same Windows account.'
    }
    if (-not $SetupPath -or -not (Test-Path -LiteralPath $SetupPath -PathType Leaf)) {
        throw 'SetupPath must identify the installer executable before deployment.'
    }
    $setup = (Resolve-Path -LiteralPath $SetupPath).Path
    . "$bundle\maintenance.ps1"
    . "$bundle\uninstall-file-recovery.ps1"
    # An interrupted older removal may have deleted some files or its Apps
    # entry. Recover its verified backup before any new deployment begins.
    foreach ($recoveryRoot in $root, $devRoot | Select-Object -Unique) {
        if (Test-Path -LiteralPath (Get-WuGaiRemovalReceiptPath $recoveryRoot)) {
            Recover-WuGaiMaintenancePublication -InstallRoot $recoveryRoot -ExpectedUserSid $sid
            Recover-WuGaiInterruptedFileRemoval -InstallRoot $recoveryRoot -ExpectedUserSid $sid `
                -Cli "$package\LiuKaiInstaller.exe"
        }
    }
    # Keep the existing durable deployment and its immutable history. The new
    # capability is an explicit, independently read-back registration step.
    & "$bundle\package-install-windows.ps1" @deploy -Execute
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $registrationText = & $tool --register $dll | Out-String
    $registrationCode = $LASTEXITCODE
    Write-Output $registrationText
    if ($registrationCode -ne 0) {
        throw 'Package was deployed, but modern-host registration failed. Preserve the log; do not reinstall blindly.'
    }
    # Registration operation success is independent of the registering manager's
    # cached view. Verify all postconditions below in a new helper process.
    $readbackText = & $tool --status $dll | Out-String
    if ($LASTEXITCODE -ne 0) { throw 'Independent registration readback failed.' }
    $readback = $readbackText | ConvertFrom-Json
    $missing = 'immersive_supported', 'input_mode_supported', 'registered', 'machine_com_registered' |
        Where-Object { $readback.$_ -ne $true }
    if ($missing -or $readback.machine_com -ne 0) { throw 'Independent modern-host readback mismatch.' }
    Write-Output $readbackText
    try {
        Publish-WuGaiUninstaller -SetupPath $setup -InstallRoot $root `
            -Version $packageManifest.version -ExpectedUserSid $sid
    } catch {
        throw 'Application deployment passed, but publishing the Windows uninstall entry failed: ' +
            $_.Exception.Message
    }
    Write-Output 'Installation complete. Reopen applications that were already running.'
    exit 0
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
} finally {
    if ($releaseLockHeld) { $releaseMutex.ReleaseMutex() }
    if ($releaseMutex) { $releaseMutex.Dispose() }
}
