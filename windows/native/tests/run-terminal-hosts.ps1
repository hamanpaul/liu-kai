# 在真正的 Windows Terminal（PowerShell 與 WSL1 分頁）、記事本與文字框宿主，用已發布的安裝檔量測輸入。
# 會安裝輸入法、改語言清單並送出系統按鍵，只能在 GitHub 代管的拋棄式執行機執行。
# 只負責安裝、送鍵、操作設定視窗與取樣；彙整與判定由 scripts/windows-terminal-hosts.py 在 Linux 也能測的邏輯完成。
param(
    [Parameter(Mandatory = $true)][string]$Downloads,
    [Parameter(Mandatory = $true)][string]$Output,
    [int]$Minutes = 0,
    [ValidateSet('Setup', 'Run')][string]$Stage = 'Setup'
)
if (-not ($env:GITHUB_ACTIONS -ceq 'true' -and $env:RUNNER_ENVIRONMENT -ceq 'github-hosted')) {
    throw 'Requires a GitHub-hosted runner.'
}
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # 一般完整性階段沒有可讀的主控台，顯示進度列會失敗
Set-StrictMode -Version 2

$clsid = '{5D7C4291-2B34-4CE8-8A11-39627105C42E}'
$profile = '{7254A21F-6EB1-4217-A42C-C27301175D90}'
$registry = "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000404\$profile"
$distro = 'liukai-hosts'
$repeatsPerBatch = 30       # 每批 30 組（180 鍵、60 字），低於主控台單行 254 字的上限
$shortBatches = 6           # 1,080 鍵，留出餘裕讓每次至少 1,000 個 keyDown
$longRepeats = 10
$intervals = @(100, 30)
$pairKeys = [uint16[]](0x41, 0x20, 0x4F, 0x45, 0x4B, 0x20)   # a 空白→對，o e k 空白→嘸
$enter = [uint16]0x0D
$utf8 = New-Object Text.UTF8Encoding($false)

New-Item -ItemType Directory -Force $Output | Out-Null
function Log([string]$text) {
    $line = '{0:HH:mm:ss.fff} {1}' -f (Get-Date), $text
    Write-Host $line
    [IO.File]::AppendAllText("$Output\log.txt", $line + "`n", $utf8)
}

Add-Type -Path (Join-Path $PSScriptRoot 'terminal_hosts_native.cs')
if ($Stage -eq 'Setup') {
    $setup = (Get-ChildItem $Downloads -Filter '*setup.exe').FullName
    $installer = Start-Process $setup -ArgumentList "/install /quiet /norestart /log $Output\setup.log" -PassThru -Wait
    if ($installer.ExitCode) { throw "installer exit $($installer.ExitCode)" }
    if (-not (Test-Path $registry)) { throw "輸入法設定檔未註冊：$registry" }
    $tip = "0404:$clsid$profile"
    $list = New-WinUserLanguageList zh-Hant-TW
    $list[0].InputMethodTips.Clear()
    $list[0].InputMethodTips.Add($tip)
    Set-WinUserLanguageList $list -Force
    Set-WinDefaultInputMethodOverride -InputTip $tip
    # 只有提升權限的這個階段能啟用；一般完整性等級呼叫固定回傳 E_FAIL，輸入法是否可用改由 Wait-ImeLoaded 判定。
    $activated = [TerminalKeys]::Activate($clsid, $profile)
    if ($activated -ne 0) { throw ('ActivateProfile failed: 0x{0:X8}' -f $activated) }
    Stop-Process -Name ctfmon -Force -ErrorAction SilentlyContinue
    # Doctor 收集程式只接受一般完整性等級的身分，所以後續工作交給 medium 啟動器。
    & (Join-Path $Downloads 'terminal_hosts_medium.exe') powershell.exe -NoProfile -ExecutionPolicy Bypass `
        -File $PSCommandPath -Downloads $Downloads -Output $Output -Minutes $Minutes -Stage Run
    exit $LASTEXITCODE
}

$conf = New-Item -ItemType Directory -Force "$env:LOCALAPPDATA\LiuKai"
[IO.File]::WriteAllText("$conf\settings.conf", @'
version=1
default_english=0
default_language=Traditional
inherit_system=0
shift_toggle=1
show_extensions=1
shift_uppercase=0
shift_lower_symbols=0
reverse_mode=Recommended
speed_hint_only=0
related_enter_space=0

'@, $utf8)
if (-not (Get-Process ctfmon -ErrorAction SilentlyContinue)) { Start-Process ctfmon.exe; Start-Sleep 2 }

$settingsExe = (Get-ChildItem (Join-Path $env:ProgramFiles 'LiuKai') -Recurse -Filter LiuKaiSettings.exe | Select-Object -First 1).FullName
$wtExe = $null
$sessionRoot = New-Item -ItemType Directory -Force (Join-Path $Downloads 'session')

function Wait-For([string]$what, [scriptblock]$test, [int]$seconds = 20) {
    for ($i = 0; $i -lt $seconds * 5; $i++) {
        $value = & $test
        # [bool][IntPtr]::Zero 是 True，布林值也不能直接和 IntPtr 比較，所以只對 IntPtr 排除零值。
        if ($value -and -not ($value -is [IntPtr] -and $value -eq [IntPtr]::Zero)) { return $value }
        Start-Sleep -Milliseconds 200
    }
    throw "逾時：$what"
}

# ---- Doctor 設定視窗（控制項編號見 windows/native/tools/settings_controls.hpp）----
$doctorToggle = 3001; $doctorStatus = 3002; $doctorResult = 3014; $doctorBefore = 3007; $doctorAfter = 3008
$doctorExport = 3010; $doctorClear = 3012; $yes = 6
function Open-Doctor {
    $script:doctor = Start-Process $settingsExe '--doctor-settings' -PassThru
    $script:top = Wait-For 'Doctor 設定視窗' { [SettingsWindow]::Top($doctor.Id, $false) }
    Start-Sleep 2
}
function Close-Doctor {
    [SettingsWindow]::Close($top)
    if (-not $doctor.WaitForExit(10000)) { throw 'Doctor 設定視窗沒有關閉' }
}
function Answer-Dialog([int]$button, [int]$seconds = 20) {
    $dialog = Wait-For '對話框' { [SettingsWindow]::Top($doctor.Id, $true) } $seconds
    Start-Sleep -Milliseconds 300
    [SettingsWindow]::Click([SettingsWindow]::Child($dialog, $button, 'Button'))
    Start-Sleep 1
    return $dialog
}
function Enable-Doctor {
    Open-Doctor
    [SettingsWindow]::Click([SettingsWindow]::Child($top, $doctorToggle, $null))
    Answer-Dialog $yes | Out-Null
    Start-Sleep 2
    Log "Doctor：$([SettingsWindow]::Text([SettingsWindow]::Child($top, $doctorStatus, $null)))"
    Close-Doctor
}
function Clear-Doctor {
    Open-Doctor
    [SettingsWindow]::Click([SettingsWindow]::Child($top, $doctorClear, $null))
    Answer-Dialog $yes | Out-Null           # 一定會有確認對話框；沒出現就逾時失敗
    $status = $top
    Wait-For 'Doctor 資料已清除。' { [SettingsWindow]::Text([SettingsWindow]::Child($status, $doctorResult, $null)) -ceq 'Doctor 資料已清除。' } | Out-Null
    Close-Doctor
}
function Export-Doctor([string]$zip) {
    Remove-Item $zip -ErrorAction SilentlyContinue
    Open-Doctor
    [SettingsWindow]::SetText([SettingsWindow]::Child($top, $doctorBefore, $null), '900')
    [SettingsWindow]::SetText([SettingsWindow]::Child($top, $doctorAfter, $null), '0')
    $button = [SettingsWindow]::Child($top, $doctorExport, $null)
    [SettingsWindow]::Click($button)        # 先建立預覽，再確認匯出
    Start-Sleep 6
    [SettingsWindow]::Click($button)
    Answer-Dialog $yes | Out-Null
    $save = Wait-For '另存新檔對話框' { [SettingsWindow]::Top($doctor.Id, $true) }
    Start-Sleep 2
    [SettingsWindow]::SetText([SettingsWindow]::Child($save, 1001, 'Edit'), $zip)
    [SettingsWindow]::Click([SettingsWindow]::Child($save, 1, 'Button'))
    Wait-For "匯出檔 $zip" { Test-Path $zip } | Out-Null
    Start-Sleep 1
    Close-Doctor
}

# ---- 宿主 ----
function Prepare-Terminal {
    Expand-Archive (Get-ChildItem $Downloads -Filter 'Microsoft.WindowsTerminal_*_x64.zip').FullName (Join-Path $Downloads 'wt')
    $script:wtExe = (Get-ChildItem (Join-Path $Downloads 'wt') -Recurse -Filter WindowsTerminal.exe).FullName
    $dir = Split-Path $wtExe
    New-Item -ItemType File (Join-Path $dir '.portable') | Out-Null
    $settings = New-Item -ItemType Directory -Force (Join-Path $dir 'settings')
    # 沒有這個設定，Doctor 不會記錄 Terminal 的每鍵資料。
    [IO.File]::WriteAllText("$settings\settings.json", '{"defaultInputScope":"alphanumericHalfWidth"}', $utf8)
    Log "Terminal：$((Get-Item $wtExe).VersionInfo.FileVersion)"
    & wsl.exe --import $distro (Join-Path $Downloads 'distro') (Get-ChildItem $Downloads -Filter 'alpine-minirootfs-*.tar.gz').FullName --version 1
    if ($LASTEXITCODE) { throw 'wsl --import 失敗' }
    Log "WSL：$(& wsl.exe -d $distro -- uname -r)"
}
function Test-OwnHost($process) {   # 執行機自己的主控台也是 Terminal（且權限較高、讀不到路徑），只認本次啟動的
    return $process.Name -eq 'notepad' -or $process.Path -like "$Downloads*"
}
function Stop-Hosts {
    Get-Process WindowsTerminal, notepad, terminal_hosts_textbox -ErrorAction SilentlyContinue |
        Where-Object { Test-OwnHost $_ } | Stop-Process -Force
    Start-Sleep 1
}
function Start-Host([string]$host_name, [string]$result, [int]$lines) {
    Remove-Item $result, "$result.request" -ErrorAction SilentlyContinue
    switch ($host_name) {
        'wt-powershell' {
            $reader = Join-Path $sessionRoot 'read.ps1'
            [IO.File]::WriteAllText($reader, '[Console]::InputEncoding=[Text.Encoding]::Unicode; $n=[int]$args[0]; ' +
                '$l=1..$n|ForEach-Object{[Console]::ReadLine()}; [IO.File]::WriteAllText($args[1],($l -join "`n")); Start-Sleep 2', $utf8)
            return Start-Process $wtExe "powershell.exe -NoProfile -ExecutionPolicy Bypass -File $reader $lines $result" -PassThru
        }
        'wt-wsl' {
            $mnt = '/mnt/' + $result.Substring(0, 1).ToLower() + $result.Substring(2).Replace('\', '/')
            return Start-Process $wtExe "wsl.exe -d $distro -- sh -c `"head -n $lines > $mnt`"" -PassThru
        }
        'notepad' { return Start-Process notepad.exe -PassThru }
        'textbox' { return Start-Process (Join-Path $Downloads 'terminal_hosts_textbox.exe') $result -PassThru }
    }
}
function Wait-ImeLoaded([string[]]$names) {
    $front = { $p = Get-Process -Id ([TerminalKeys]::ForegroundPid()) -ErrorAction SilentlyContinue
        if ($p -and $names -contains $p.ProcessName -and (Test-OwnHost $p)) { $p } }
    $process = Wait-For "前景宿主 $names" $front 30
    $loaded = { $process.Refresh()   # 模組清單會快取；程序剛啟動時可能是空值
        [bool](@($process.Modules) | Where-Object { $_ -and $_.FileName -match 'LiuKai' }) }
    Start-Sleep 3
    if (-not (& $loaded)) {   # 新程序尚未載入時，在前景重新啟用一次並重查
        [TerminalKeys]::Activate($clsid, $profile) | Out-Null
        Start-Sleep 2
        if (-not (& $loaded)) { throw "輸入法沒有載入 $($process.ProcessName)" }
    }
}
$foreground = @{ 'wt-powershell' = 'WindowsTerminal'; 'wt-wsl' = 'WindowsTerminal'; 'notepad' = 'notepad'; 'textbox' = 'terminal_hosts_textbox' }
function Batch-Keys([int]$repeats) { $keys = @(); 1..$repeats | ForEach-Object { $keys += $pairKeys }; return [uint16[]]$keys }
function Read-Result([string]$host_name, [string]$result) {
    if ($host_name -eq 'notepad') {
        [TerminalKeys]::Chord(0x11, 0x41); [TerminalKeys]::Chord(0x11, 0x43)   # Ctrl+A、Ctrl+C
        return [string](Get-Clipboard -Raw)
    }
    if ($host_name -eq 'textbox') { New-Item -ItemType File "$result.request" | Out-Null }
    Wait-For "$host_name 讀回檔" { Test-Path $result } 30 | Out-Null
    Start-Sleep 1
    return ([IO.File]::ReadAllText($result, $utf8)) -replace "\r?\n$", ''
}

# ---- 短測 ----
function Invoke-ShortRuns {
    $runs = @()
    foreach ($host_name in 'wt-powershell', 'wt-wsl', 'notepad', 'textbox') {
        foreach ($interval in $intervals) {
            $terminal = $host_name -like 'wt-*'
            $batches = if ($terminal) { $shortBatches } else { 1 }
            $repeats = if ($terminal) { $repeatsPerBatch } else { $shortBatches * $repeatsPerBatch }
            $line = '對嘸' * $repeats
            $expected = if ($terminal) { (1..$batches | ForEach-Object { $line }) -join "`n" } else { $line }
            $result = Join-Path $sessionRoot "$host_name-$interval.txt"
            Stop-Hosts
            Clear-Doctor
            $process = Start-Host $host_name $result $batches
            Wait-ImeLoaded @($foreground[$host_name])
            $worst = 0.0
            foreach ($batch in 1..$batches) {
                $worst = [Math]::Max($worst, [TerminalKeys]::Type((Batch-Keys $repeats), $interval))
                if ($terminal) { [TerminalKeys]::Type([uint16[]]@($enter), $interval) | Out-Null }
            }
            Start-Sleep 1
            $actual = Read-Result $host_name $result
            $zip = Join-Path $Output "doctor-$host_name-$interval.zip"
            $latency = $host_name -ne 'notepad'
            if ($latency) { Export-Doctor $zip }
            Log "$host_name ${interval}ms 全文相符=$($actual -ceq $expected) 計時最大偏差=$([Math]::Round($worst, 1))ms"
            $runs += [ordered]@{ host = $host_name; interval_ms = $interval; expected = $expected; actual = $actual
                latency = $latency; min_keys = 1000; doctor_zip = $(if ($latency) { $zip } else { $null }) }
        }
    }
    Stop-Hosts
    [IO.File]::WriteAllText("$Output\runs.json", (ConvertTo-Json -InputObject $runs -Depth 4), $utf8)
}

# ---- 長跑 ----
function Get-Targets {
    $collector = Get-CimInstance Win32_Process -Filter "Name='LiuKaiSettings.exe'" |
        Where-Object { $_.CommandLine -notmatch 'doctor-settings' } | Select-Object -First 1
    return [ordered]@{
        WindowsTerminal = Get-Process -Id $script:longPid -ErrorAction SilentlyContinue
        ctfmon = Get-Process ctfmon -ErrorAction SilentlyContinue | Select-Object -First 1
        LiuKaiSettings = $(if ($collector) { Get-Process -Id $collector.ProcessId -ErrorAction SilentlyContinue })
    }
}
function Sample-Processes([int]$minute) {
    $targets = Get-Targets
    foreach ($name in $targets.Keys) {
        $p = $targets[$name]
        if ($p) { $p.Refresh(); $row = "$minute,$name,$($p.Id),$($p.PrivateMemorySize64),$($p.HandleCount),$($p.TotalProcessorTime.TotalSeconds),1" }
        else { $row = "$minute,$name,0,0,0,0,0"; Log "$name 在第 $minute 分鐘消失" }
        [IO.File]::AppendAllText("$Output\resources.csv", $row + "`n", $utf8)
    }
}
# 以允許對方同時寫入的方式讀回檔案；只回傳以換行結尾的完整行，寫到一半的行留待下次輪詢。
function Read-CompleteLines([string]$path) {
    $stream = New-Object IO.FileStream($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { $text = (New-Object IO.StreamReader($stream, $utf8)).ReadToEnd() } finally { $stream.Dispose() }
    $end = $text.LastIndexOf("`n")
    if ($end -ge 0) { $text.Substring(0, $end).Split("`n") }
}

function Invoke-LongRun {
    $result = Join-Path $sessionRoot 'long.txt'
    Remove-Item $result -ErrorAction SilentlyContinue
    $reader = Join-Path $sessionRoot 'long-read.ps1'
    [IO.File]::WriteAllText($reader, '[Console]::InputEncoding=[Text.Encoding]::Unicode; while($true){[IO.File]::AppendAllText($args[0],[Console]::ReadLine()+"`n")}', $utf8)
    Stop-Hosts
    Clear-Doctor
    $wt = Start-Process $wtExe "powershell.exe -NoProfile -ExecutionPolicy Bypass -File $reader $result" -PassThru
    Wait-ImeLoaded @('WindowsTerminal')
    $script:longPid = [TerminalKeys]::ForegroundPid()
    [IO.File]::WriteAllText("$Output\resources.csv", "minute,process,pid,private_bytes,handles,cpu_seconds,present`n", $utf8)
    $expected = '對嘸' * $longRepeats
    $batches = @()
    $clock = [Diagnostics.Stopwatch]::StartNew()
    for ($minute = 0; $minute -lt $Minutes; $minute++) {
        [TerminalKeys]::Type((Batch-Keys $longRepeats), 100) | Out-Null
        [TerminalKeys]::Type([uint16[]]@($enter), 100) | Out-Null
        $lines = @()
        for ($i = 0; $i -lt 50 -and $lines.Count -le $minute; $i++) {
            Start-Sleep -Milliseconds 200
            if (Test-Path $result) { $lines = @(Read-CompleteLines $result) }
        }
        $batches += [ordered]@{ minute = $minute; expected = $expected; actual = $(if ($lines.Count -gt $minute) { $lines[$minute] } else { '' }) }
        Sample-Processes $minute
        if (-not (Get-Process -Id $script:longPid -ErrorAction SilentlyContinue)) { Log 'Terminal 已結束，長跑中止'; break }
        $wait = ($minute + 1) * 60000 - $clock.ElapsedMilliseconds
        if ($wait -gt 0) { Start-Sleep -Milliseconds $wait }
    }
    # Doctor 記錄上限 32 MiB，只匯出最後一段（最近 900 秒）。
    Export-Doctor (Join-Path $Output 'doctor-long-tail.zip')
    [IO.File]::WriteAllText("$Output\batches.json", (ConvertTo-Json -InputObject $batches -Depth 4), $utf8)
    Stop-Hosts
}

Enable-Doctor
Prepare-Terminal
if ($Minutes -gt 0) { Invoke-LongRun } else { Invoke-ShortRuns }
exit 0
