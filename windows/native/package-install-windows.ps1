param(
    [Parameter(Mandatory=$true)][string]$PackageRoot,
    [string]$InstallRoot = (Join-Path $env:ProgramFiles 'LiuKai'),
    [switch]$Execute,
    [string]$ExpectedUserSid = '',
    [switch]$MachineComX64
)
$ErrorActionPreference = 'Stop'

function Assert-Absolute([string]$Path, [string]$Name) {
    if ($Path -notmatch '^(?:[A-Za-z]:\\|\\\\[^\\]+\\[^\\]+\\)') { throw "$Name 必須是絕對路徑。" }
    $full = [IO.Path]::GetFullPath($Path)
    if ($full.Length -le 3) { throw "$Name 不可為磁碟根目錄。" }
    return $full.TrimEnd('\')
}
function Hash([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "缺少檔案：$Path" }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Assert-MachineComCliStatus([object]$Status) {
    $machine = @($Status.resources | Where-Object { $_.name -ceq 'com-machine-x64' })
    if ($machine.Count -ne 1 -or $machine[0].scope -cne 'machine' -or $machine[0].hive -cne 'HKLM' -or
        $machine[0].registry_view -ne 64 -or $machine[0].read_result -ne 0) {
        throw 'Packaged lifecycle CLI cannot independently read the explicit HKLM64 COM resource.'
    }
}
function Assert-MachineComCliExit([int]$Code, [string]$Output) {
    if ($Code -ne 0) {
        throw "Machine COM status check failed (exit $Code); deployment has not started. CLI output: $Output"
    }
}
function Read-ExactUtf8([string]$Path) {
    [Text.UTF8Encoding]::new($false, $true).GetString([IO.File]::ReadAllBytes($Path))
}

try {
    $package = Assert-Absolute $PackageRoot '套件目錄'
    $target = Assert-Absolute $InstallRoot '安裝目錄'
    if (-not (Test-Path -LiteralPath $package -PathType Container)) { throw '套件目錄不存在。' }
    $manifest = Read-ExactUtf8 "$package\manifest.json" | ConvertFrom-Json
    if ($manifest.format -ne 'liukai-windows-package-v1' -or $manifest.installer_cli -ne 'LiuKaiInstaller.exe' -or
        $manifest.branding -ne 'shared/branding.dll' -or $manifest.architectures.Count -ne 1 -or
        $manifest.architectures[0] -ne 'x64' -or
        $manifest.version -notmatch '^(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63}$') {
        throw '套件 manifest 不是有效的 x64 發佈格式。'
    }
    # 列數相同、不得重複，且每列都是已知檔名，就代表沒有缺檔。
    $names = 'BoshiamyTsf.dll', 'LiuKaiLookup.exe', 'LiuKaiSettings.exe', 'dictionary.a2', 'overflow.a2', 'readings.tsv',
        'recommended-codes.tsv', 'recommended-codes-source.json', 'phonetic-candidates.tsv',
        'phonetic-candidates-source.json', 'THIRD_PARTY_NOTICES.md' |
        ForEach-Object { "versions/$($manifest.version)/x64/$_" }
    $names += 'LiuKaiInstaller.exe', 'shared/branding.dll'
    if ($manifest.files.Count -ne $names.Count) { throw '套件 manifest 檔案數量不符。' }
    $seen = @{}
    foreach ($row in $manifest.files) {
        $relative = [string]$row.path
        if ($relative -notin $names -or $seen.ContainsKey($relative) -or $row.sha256 -cnotmatch '^[0-9a-f]{64}$' -or
            $row.bytes -lt 0) { throw '套件 manifest 有未知、重複或無效的檔案紀錄。' }
        $seen[$relative] = $true
        $path = "$package\$($relative.Replace('/','\'))"
        if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Hash $path) -cne $row.sha256 -or
            ([IO.FileInfo]$path).Length -ne [long]$row.bytes) { throw "套件檔案與 manifest 不符：$relative" }
    }
    $mode, $oldVersion, $oldCli, $oldBrand = 'fresh', '-', '-', '-'
    if (Test-Path -LiteralPath $target) {
        if (-not (Test-Path -LiteralPath $target -PathType Container)) { throw '安裝目錄不是資料夾。' }
        $statePath = "$target\.liukai-install-state"
        if (-not (Test-Path -LiteralPath $statePath -PathType Leaf)) {
            throw '安裝目錄已存在但沒有可辨識的 LiuKai 安裝狀態；拒絕覆寫。'
        }
        $format = '\Aliukai-install-state-v1\nowner=LiuKai-TSF-v1\n' +
            'current=((?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,63})\n' +
            'cli_sha256=([0-9a-f]{64})\nbranding_sha256=([0-9a-f]{64})\n\z'
        if ((Read-ExactUtf8 $statePath) -cnotmatch $format) { throw '既有安裝狀態格式或擁有者不符。' }
        $mode, $oldVersion, $oldCli, $oldBrand = 'upgrade', $Matches[1], $Matches[2], $Matches[3]
        if ((Hash "$target\LiuKaiInstaller.exe") -cne $oldCli -or (Hash "$target\shared\branding.dll") -cne $oldBrand) {
            throw '既有安裝檔案與其狀態雜湊不符；拒絕升級。'
        }
    }
    $arguments = @('--deploy-package', $package, $target, $oldVersion, $oldCli, $oldBrand, '--diagnostic-trace')
    if ($MachineComX64) { $arguments += '--machine-com-x64' }
    $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    $sid = $principal.Identity.User.Value
    if ($ExpectedUserSid -and $sid -cne $ExpectedUserSid) { throw "目前執行帳號 SID 與預期不符：$sid" }
    $cli = "$package\LiuKaiInstaller.exe"
    if (-not $Execute) {
        [ordered]@{kind='liukai-package-install-plan'; mode=$mode; package_root=$package; install_root=$target;
            package_version=$manifest.version; manifest_sha256=(Hash "$package\manifest.json");
            package_cli_sha256=(Hash $cli); user_sid=$sid; machine_com_x64=[bool]$MachineComX64;
            command_arguments=$arguments; executed=$false} | ConvertTo-Json -Depth 4
        exit 0
    }
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw '請以同一 Windows 帳號的系統管理員 PowerShell 執行；未開始安裝。'
    }
    if ($MachineComX64) {
        $scopeText = & $cli '--status' '--machine-com-x64' 2>&1 | Out-String
        Assert-MachineComCliExit $LASTEXITCODE $scopeText
        Assert-MachineComCliStatus ($scopeText | ConvertFrom-Json)
    }
    $accessText = & $cli '--check-deployment-access' $sid 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "TSF 部署權限檢查未通過（exit $LASTEXITCODE）：$accessText" }
    $access = $accessText | ConvertFrom-Json
    if ($access.access_ready -ne $true -or $access.expected_user_sid -and
        $access.expected_user_sid -cne $sid) { throw 'TSF 部署權限或帳號不符；未開始安裝。' }
    & $cli @arguments
    $code = $LASTEXITCODE
    if ($code -ne 0) {
        [Console]::Error.WriteLine("LiuKai 部署失敗（installer exit $code）；保留交易紀錄，請勿盲目重試。")
    }
    exit $code
} catch {
    [Console]::Error.WriteLine("LiuKai 安裝入口拒絕執行：$($_.Exception.Message)")
    exit 2
}
