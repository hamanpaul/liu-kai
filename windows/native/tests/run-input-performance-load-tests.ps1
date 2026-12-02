param(
    [Parameter(Mandatory=$true)][string]$WorkDir,
    [switch]$ChildProbe
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
$work = [IO.Path]::GetFullPath($WorkDir)
$workRoot = [IO.Path]::GetPathRoot($work)
if ($work.Length -gt $workRoot.Length) {
    $directorySeparators = [char[]]@(
        [IO.Path]::DirectorySeparatorChar,
        [IO.Path]::AltDirectorySeparatorChar
    )
    $work = $workRoot +
        $work.Substring($workRoot.Length).TrimEnd($directorySeparators)
}
$utf8 = New-Object Text.UTF8Encoding($false)

function Require([bool]$ok, [string]$message) {
    if (-not $ok) { throw $message }
}

function Write-LoadProgress {
    param([string]$Path, [string]$Phase, [int]$GcIndex, [int]$Completed)
    $row = [ordered]@{
        event = $Phase
        gc_index = $GcIndex
        completed = $Completed
        utc = [DateTime]::UtcNow.ToString('o')
        pid = $PID
    }
    $bytes = $utf8.GetBytes(($row | ConvertTo-Json -Compress) + "`n")
    $stream = [IO.File]::Open($Path, [IO.FileMode]::Append,
        [IO.FileAccess]::Write, [IO.FileShare]::Read)
    try {
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush($true)
    } finally {
        $stream.Dispose()
    }
}

function Write-LoadResult([string]$Path, [Collections.IDictionary]$Result) {
    [IO.File]::WriteAllText($Path, ($Result | ConvertTo-Json -Depth 8), $utf8)
}

function Invoke-LoadChildProbe {
    Require (Test-Path -LiteralPath $work -PathType Container) `
        'Child probe requires the parent work directory.'
    $progressPath = Join-Path $work 'child-progress.jsonl'
    $resultPath = Join-Path $work 'child-result.json'
    Require (-not (Test-Path -LiteralPath $progressPath)) 'Child progress already exists.'
    Require (-not (Test-Path -LiteralPath $resultPath)) 'Child result already exists.'
    [IO.File]::WriteAllText($progressPath, '', $utf8)
    $result = [ordered]@{
        schema = 'liukai-input-performance-load-child-v1'
        outcome = 'FAIL'
        progress_path = $progressPath
        worker_count = 1
        gc_collect_calls_completed = 0
        gc_wait_calls_completed = 0
        load_cpu_cores = $null
        load_cpu_sample_ms = 500
        all_workers_stopped = $false
        error = $null
        stop_error = $null
    }
    $started = $false
    $stopped = $false
    try {
        . (Join-Path $PSScriptRoot 'input-performance-load.ps1')
        Initialize-InputPerformanceLoad
        [LiuKaiGuestCpuLoad]::Start()
        $started = $true
        for ($gcIndex = 1; $gcIndex -le 10; ++$gcIndex) {
            Write-LoadProgress $progressPath 'before_gc' $gcIndex ($gcIndex - 1)
            [GC]::Collect()
            [GC]::WaitForPendingFinalizers()
            $result.gc_collect_calls_completed = $gcIndex
            $result.gc_wait_calls_completed = $gcIndex
            Write-LoadProgress $progressPath 'after_gc' $gcIndex $gcIndex
        }

        $process = [Diagnostics.Process]::GetCurrentProcess()
        $process.Refresh()
        $cpuBefore = $process.TotalProcessorTime.TotalSeconds
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while ($clock.Elapsed.TotalMilliseconds -lt 500) {
            $remainingMilliseconds = 500 - $clock.Elapsed.TotalMilliseconds
            $sleepMilliseconds = [int][math]::Ceiling($remainingMilliseconds)
            if ($sleepMilliseconds -lt 1) { $sleepMilliseconds = 1 }
            [Threading.Thread]::Sleep($sleepMilliseconds)
        }
        $clock.Stop()
        $process.Refresh()
        $cpuAfter = $process.TotalProcessorTime.TotalSeconds
        $cpuCores = ($cpuAfter - $cpuBefore) / $clock.Elapsed.TotalSeconds
        $result.load_cpu_cores = [math]::Round($cpuCores, 6)
        Require ($clock.Elapsed.TotalMilliseconds -ge 500) 'CPU sample interval missing.'
        Require ($cpuCores -ge 0.5) 'Busy load did not sustain at least 0.5 CPU core.'
    } catch {
        $result.error = $_.Exception.Message
        $result.error_line = $_.InvocationInfo.ScriptLineNumber
    } finally {
        if ($started) {
            try {
                [LiuKaiGuestCpuLoad]::Stop()
                $stopped = $true
            } catch {
                $result.stop_error = $_.Exception.Message
            }
        }
    }
    $result.all_workers_stopped = $stopped
    if ($result.gc_collect_calls_completed -eq 10 -and
        $result.gc_wait_calls_completed -eq 10 -and
        $result.load_cpu_cores -ge 0.5 -and
        $result.all_workers_stopped -eq $true -and
        $null -eq $result.error -and
        $null -eq $result.stop_error) {
        $result.outcome = 'PASS'
    }
    Write-LoadResult $resultPath $result
    if ($result.outcome -cne 'PASS') { exit 1 }
}

function Invoke-LoadParentProbe {
    Require (-not (Test-Path -LiteralPath $work)) 'Test directory already exists.'
    [IO.Directory]::CreateDirectory($work) | Out-Null
    $progressPath = Join-Path $work 'child-progress.jsonl'
    $childResultPath = Join-Path $work 'child-result.json'
    $contractPath = Join-Path $work 'input-performance-load-result.json'
    $receipt = [ordered]@{
        schema = 'liukai-input-performance-load-v1'
        outcome = 'FAIL'
        work_dir = $work
        child_progress_path = $progressPath
        child_result_path = $childResultPath
        child_timed_out = $null
        child_exit_code = $null
        child_normal_exit = $false
        completed_gc_collections = 0
        sampled_load_cpu_cores = $null
        all_workers_stopped = $false
        error = $null
    }
    try {
        . (Join-Path $PSScriptRoot 'input-host-process.ps1')
        $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        $runs = @(Invoke-InputHostProcess `
            -FilePath $ps `
            -Arguments @(
                '-NoProfile',
                '-NonInteractive',
                '-ExecutionPolicy', 'Bypass',
                "-File `"$((Resolve-Path -LiteralPath $PSCommandPath).Path)`"",
                '-ChildProbe',
                "-WorkDir `"$work`""
            ) `
            -Name 'input-performance-load-child' `
            -WorkingDirectory $work `
            -StdoutPath (Join-Path $work 'child.stdout.txt') `
            -StderrPath (Join-Path $work 'child.stderr.txt') `
            -TimeoutMs 15000)
        Require ($runs.Count -eq 1) 'Owned process helper returned an invalid result.'
        $run = $runs[0]
        $timedOut = $run.PSObject.Properties['timed_out']
        $exitCode = $run.PSObject.Properties['exit_code']
        Require ($null -ne $timedOut -and $null -ne $exitCode) `
            'Owned process helper omitted timeout or exit truth.'
        $receipt.child_timed_out = [bool]$timedOut.Value
        $receipt.child_exit_code = $exitCode.Value
        $receipt.child_normal_exit = (-not $receipt.child_timed_out -and
            $null -ne $receipt.child_exit_code -and
            [int]$receipt.child_exit_code -eq 0)
        Require (-not $receipt.child_timed_out) 'Load probe child timed out.'
        Require ($receipt.child_normal_exit) 'Load probe child did not exit normally.'
        Require (Test-Path -LiteralPath $childResultPath -PathType Leaf) `
            'Load probe child result is missing.'
        Require (Test-Path -LiteralPath $progressPath -PathType Leaf) `
            'Load probe child progress is missing.'

        $child = [IO.File]::ReadAllText($childResultPath, [Text.Encoding]::UTF8) |
            ConvertFrom-Json
        $progress = @(Get-Content -LiteralPath $progressPath | ForEach-Object {
            $_ | ConvertFrom-Json
        })
        Require ($progress.Count -eq 20) 'Load probe did not record ten before/after pairs.'
        for ($index = 1; $index -le 10; ++$index) {
            $before = $progress[($index - 1) * 2]
            $after = $progress[(($index - 1) * 2) + 1]
            Require ($before.event -ceq 'before_gc' -and
                $before.gc_index -eq $index -and
                $before.completed -eq ($index - 1) -and
                $after.event -ceq 'after_gc' -and
                $after.gc_index -eq $index -and
                $after.completed -eq $index) `
                'Load probe GC progress contract mismatch.'
        }
        Require ($child.schema -ceq 'liukai-input-performance-load-child-v1' -and
            $child.outcome -ceq 'PASS' -and
            $child.worker_count -eq 1 -and
            $child.gc_collect_calls_completed -eq 10 -and
            $child.gc_wait_calls_completed -eq 10 -and
            $child.load_cpu_cores -ge 0.5 -and
            $child.all_workers_stopped -eq $true) `
            'Load probe child contract failed.'
        $receipt.completed_gc_collections = $child.gc_collect_calls_completed
        $receipt.sampled_load_cpu_cores = $child.load_cpu_cores
        $receipt.all_workers_stopped = $child.all_workers_stopped
        $receipt.outcome = 'PASS'
    } catch {
        $receipt.error = $_.Exception.Message
        $receipt.error_line = $_.InvocationInfo.ScriptLineNumber
    } finally {
        Write-LoadResult $contractPath $receipt
    }
    if ($receipt.outcome -cne 'PASS') { exit 1 }
}

if ($ChildProbe) {
    Invoke-LoadChildProbe
} else {
    Invoke-LoadParentProbe
}
