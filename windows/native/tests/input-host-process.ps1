function Complete-InputHostTask {
    param(
        [Parameter(Mandatory = $true)]
        [System.Threading.Tasks.Task]$Task,
        [int]$TimeoutMs
    )
    if ($TimeoutMs -lt 0) { $TimeoutMs = 0 }
    try {
        if (-not $Task.IsCompleted) {
            [bool]$completed = $Task.Wait($TimeoutMs)
            if (-not $completed) {
                return [pscustomobject]@{
                    completed = $false
                    timed_out = $true
                    error = $null
                }
            }
        }
        $null = $Task.GetAwaiter().GetResult()
        return [pscustomobject]@{
            completed = $true
            timed_out = $false
            error = $null
        }
    }
    catch {
        return [pscustomobject]@{
            completed = $true
            timed_out = $false
            error = $_.Exception.Message
        }
    }
}

function Invoke-InputHostProcess {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [Parameter(Mandatory = $true)][string[]]$Arguments,
        [Parameter(Mandatory = $true)][string]$Name,
        [Parameter(Mandatory = $true)][string]$WorkingDirectory,
        [Parameter(Mandatory = $true)][string]$StdoutPath,
        [Parameter(Mandatory = $true)][string]$StderrPath,
        [int]$TimeoutMs = 30000,
        [int]$DrainTimeoutMs = 5000
    )

    if ($TimeoutMs -le 0) {
        throw 'TimeoutMs must be positive.'
    }
    if ($DrainTimeoutMs -lt 0) {
        throw 'DrainTimeoutMs cannot be negative.'
    }

    $working = [IO.Path]::GetFullPath($WorkingDirectory)
    $stdout = [IO.Path]::GetFullPath($StdoutPath)
    $stderr = [IO.Path]::GetFullPath($StderrPath)
    foreach ($directory in @(
        [IO.Path]::GetDirectoryName($stdout),
        [IO.Path]::GetDirectoryName($stderr)
    )) {
        if (-not [string]::IsNullOrEmpty($directory)) {
            [IO.Directory]::CreateDirectory($directory) | Out-Null
        }
    }

    $process = New-Object System.Diagnostics.Process
    $startInfo = New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName = $FilePath
    $startInfo.Arguments = $Arguments -join ' '
    $startInfo.WorkingDirectory = $working
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process.StartInfo = $startInfo

    $stdoutStream = $null
    $stderrStream = $null
    $stdoutTask = $null
    $stderrTask = $null
    $processPid = $null
    $timedOut = $false
    $processKilled = $false
    $processKillWaitTimedOut = $false
    $processError = $null
    $drainTimedOut = $false
    $drainError = $null
    $stdoutDrained = $false
    $stderrDrained = $false
    $started = $false
    try {
        $stdoutStream = New-Object System.IO.FileStream(
            $stdout,
            [IO.FileMode]::Create,
            [IO.FileAccess]::Write,
            [IO.FileShare]::Read,
            81920,
            $false
        )
        $stderrStream = New-Object System.IO.FileStream(
            $stderr,
            [IO.FileMode]::Create,
            [IO.FileAccess]::Write,
            [IO.FileShare]::Read,
            81920,
            $false
        )

        if (-not $process.Start()) {
            throw "Process '$Name' did not start."
        }
        $started = $true
        $processPid = $process.Id
        $stdoutTask = $process.StandardOutput.BaseStream.CopyToAsync(
            $stdoutStream)
        $stderrTask = $process.StandardError.BaseStream.CopyToAsync(
            $stderrStream)

        if (-not $process.WaitForExit($TimeoutMs)) {
            $timedOut = $true
            if (-not $process.HasExited) {
                $process.Kill()
                $processKilled = $true
            }
            if (-not $process.WaitForExit(5000)) {
                $processKillWaitTimedOut = $true
            }
        }

        $rawExitCode = $null
        if (-not $processKillWaitTimedOut -and $process.HasExited) {
            $rawExitCode = $process.ExitCode
            if ($null -eq $rawExitCode) {
                $processError =
                    "Process '$Name' exited without a readable ExitCode."
            }
        }

        $drainClock = [Diagnostics.Stopwatch]::StartNew()
        $stdoutCompletion = Complete-InputHostTask `
            -Task $stdoutTask -TimeoutMs $DrainTimeoutMs
        $remainingMs = [Math]::Max(
            0,
            $DrainTimeoutMs - [int]$drainClock.ElapsedMilliseconds)
        $stderrCompletion = Complete-InputHostTask `
            -Task $stderrTask -TimeoutMs $remainingMs
        $drainClock.Stop()
        $stdoutDrained = $stdoutCompletion.completed -and
            [string]::IsNullOrEmpty($stdoutCompletion.error)
        $stderrDrained = $stderrCompletion.completed -and
            [string]::IsNullOrEmpty($stderrCompletion.error)
        $drainTimedOut =
            $stdoutCompletion.timed_out -or $stderrCompletion.timed_out
        if (-not $drainTimedOut) {
            if ($stdoutCompletion.error) {
                $drainError = $stdoutCompletion.error
            }
            elseif ($stderrCompletion.error) {
                $drainError = $stderrCompletion.error
            }
        }
        if ($stdoutDrained) { $stdoutStream.Flush() }
        if ($stderrDrained) { $stderrStream.Flush() }

        $errorReason = $null
        if ($processKillWaitTimedOut) {
            $errorReason = 'process_kill_wait_timeout'
        }
        elseif ($timedOut) {
            $errorReason = 'process_timeout'
        }
        elseif ($processError) {
            $errorReason = 'process_exit_code_unreadable'
        }
        elseif ($drainTimedOut) {
            $errorReason = 'stream_drain_timeout'
        }
        elseif ($drainError) {
            $errorReason = 'stream_drain_error'
        }
        $exitCode = $null
        if ($null -ne $rawExitCode) {
            [int]$exitCode = $rawExitCode
        }
        return [pscustomobject]@{
            name = $Name
            pid = $processPid
            exit_code = $exitCode
            timed_out = $timedOut
            process_killed = $processKilled
            process_kill_wait_timed_out = $processKillWaitTimedOut
            drain_timed_out = $drainTimedOut
            stdout_drained = $stdoutDrained
            stderr_drained = $stderrDrained
            error_reason = $errorReason
            cleanup_error = if ($drainError) {
                $drainError
            } else {
                $processError
            }
            stdout = $stdout
            stderr = $stderr
            command_line = $startInfo.Arguments
        }
    }
    finally {
        if ($started) {
            if ($null -ne $stdoutTask -and
                -not $stdoutTask.IsCompleted) {
                try { $process.StandardOutput.BaseStream.Dispose() }
                catch { }
            }
            if ($null -ne $stderrTask -and
                -not $stderrTask.IsCompleted) {
                try { $process.StandardError.BaseStream.Dispose() }
                catch { }
            }
            if ($null -ne $stdoutTask -and
                -not $stdoutTask.IsCompleted) {
                $null = Complete-InputHostTask `
                    -Task $stdoutTask -TimeoutMs 250
            }
            if ($null -ne $stderrTask -and
                -not $stderrTask.IsCompleted) {
                $null = Complete-InputHostTask `
                    -Task $stderrTask -TimeoutMs 250
            }
        }
        if ($null -ne $stdoutStream) { $stdoutStream.Dispose() }
        if ($null -ne $stderrStream) { $stderrStream.Dispose() }
        $process.Dispose()
    }
}
