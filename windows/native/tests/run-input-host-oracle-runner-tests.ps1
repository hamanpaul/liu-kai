param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir,
    [switch]$Child
)
$ErrorActionPreference = 'Stop'
$nativePowerShell = (Get-Command powershell.exe -ErrorAction Stop).Source
$runner = (Resolve-Path -LiteralPath (
    Join-Path $PSScriptRoot 'run-input-host-oracle-tests.ps1'
) -ErrorAction Stop).Path
$compiler = (Resolve-Path -LiteralPath (
    Join-Path $ToolchainBin 'g++.exe'
) -ErrorAction Stop).Path
$toolchainDir = Split-Path -Parent $compiler
if ($toolchainDir -cne [IO.Path]::GetPathRoot($toolchainDir)) {
    $toolchainDir = $toolchainDir.TrimEnd([char[]]@('\', '/'))
}
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
if ($work -cne [IO.Path]::GetPathRoot($work)) {
    $work = $work.TrimEnd([char[]]@('\', '/'))
}
$powershellWorkingDirectory = Join-Path $work 'PowerShell PWD with space'
$dotnetWorkingDirectory = Join-Path $work 'different dotnet cwd'
$relativeOutput = 'relative oracle output with space'
$expectedOutput = Join-Path $powershellWorkingDirectory $relativeOutput
$wrongOutput = Join-Path $dotnetWorkingDirectory $relativeOutput

if ($Child) {
    if ($PSVersionTable.PSVersion.Major -ne 5) {
        throw "Runner regression requires native Windows PowerShell 5, got $($PSVersionTable.PSVersion)."
    }
    if (-not (Test-Path -LiteralPath $powershellWorkingDirectory -PathType Container) -or
        -not (Test-Path -LiteralPath $dotnetWorkingDirectory -PathType Container)) {
        throw 'Child process did not receive its owned working directories.'
    }
    Set-Location -LiteralPath $powershellWorkingDirectory
    [Environment]::CurrentDirectory = $dotnetWorkingDirectory
    $context = [ordered]@{
        powershell_major = $PSVersionTable.PSVersion.Major
        powershell_pwd = (Get-Location).ProviderPath
        dotnet_current_directory = [Environment]::CurrentDirectory
        relative_work_dir = $relativeOutput
        compiler = $compiler
    }
    [IO.File]::WriteAllText(
        (Join-Path $work 'child-context.json'),
        ($context | ConvertTo-Json -Depth 4),
        (New-Object Text.UTF8Encoding($false))
    )
    if ($context.powershell_pwd -cne $powershellWorkingDirectory -or
        $context.dotnet_current_directory -cne $dotnetWorkingDirectory) {
        throw 'PowerShell PWD and .NET CurrentDirectory setup did not diverge.'
    }
    & $runner -ToolchainBin (Split-Path -Parent $compiler) -WorkDir $relativeOutput
    exit $LASTEXITCODE
}

if (Test-Path -LiteralPath $work) {
    throw 'Runner regression directory already exists.'
}
[IO.Directory]::CreateDirectory($powershellWorkingDirectory) | Out-Null
[IO.Directory]::CreateDirectory($dotnetWorkingDirectory) | Out-Null
$childStdout = Join-Path $work 'child.stdout.txt'
$childStderr = Join-Path $work 'child.stderr.txt'
$arguments = @(
    '-NoProfile',
    '-NonInteractive',
    '-ExecutionPolicy',
    'Bypass',
    '-File',
    ('"' + $PSCommandPath + '"'),
    '-ToolchainBin',
    ('"' + $toolchainDir + '"'),
    '-WorkDir',
    ('"' + $work + '"'),
    '-Child'
)
$childProcess = Start-Process -FilePath $nativePowerShell -ArgumentList $arguments `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $childStdout -RedirectStandardError $childStderr
$expectedNames = @(
    'input_host_oracle_tests.exe',
    'result.json',
    'test.stdout.txt',
    'test.stderr.txt'
)
$expectedArtifacts = @($expectedNames | ForEach-Object {
    Test-Path -LiteralPath (Join-Path $expectedOutput $_) -PathType Leaf
})
$wrongArtifacts = @($expectedNames | ForEach-Object {
    Test-Path -LiteralPath (Join-Path $wrongOutput $_) -PathType Leaf
})
$passed = $childProcess.ExitCode -eq 0 -and
    @($expectedArtifacts | Where-Object { -not $_ }).Count -eq 0 -and
    @($wrongArtifacts | Where-Object { $_ }).Count -eq 0
$result = [ordered]@{
    stage = 'runner-relative-workdir'
    powershell = $nativePowerShell
    child_exit = $childProcess.ExitCode
    powershell_pwd = $powershellWorkingDirectory
    dotnet_current_directory = $dotnetWorkingDirectory
    relative_work_dir = $relativeOutput
    expected_output = $expectedOutput
    wrong_output = $wrongOutput
    expected_artifacts_present = $expectedArtifacts
    wrong_artifacts_present = $wrongArtifacts
    passed = $passed
    child_stdout = $childStdout
    child_stderr = $childStderr
}
$resultText = $result | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText(
    (Join-Path $work 'result.json'),
    $resultText,
    (New-Object Text.UTF8Encoding($false))
)
Write-Output $resultText
if (-not $passed) {
    [Console]::Error.WriteLine(
        'Runner-relative WorkDir regression failed: artifacts were not exclusively under PowerShell PWD.'
    )
    exit 1
}
exit 0
