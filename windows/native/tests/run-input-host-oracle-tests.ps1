param(
    [Parameter(Mandatory = $true)][string]$ToolchainBin,
    [Parameter(Mandatory = $true)][string]$WorkDir
)
$ErrorActionPreference = 'Stop'
$compiler = (Resolve-Path -LiteralPath (Join-Path $ToolchainBin 'g++.exe') -ErrorAction Stop).Path
$windowsTargetFlags = & (Join-Path $PSScriptRoot '..\windows-target-flags.ps1')
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)
if (Test-Path -LiteralPath $work) { throw 'Oracle test directory already exists.' }
[IO.Directory]::CreateDirectory($work) | Out-Null
$testSource = Join-Path $PSScriptRoot 'input_host_oracle_tests.cpp'
$testExe = Join-Path $work 'input_host_oracle_tests.exe'
$compileStdout = Join-Path $work 'compile.stdout.txt'
$compileStderr = Join-Path $work 'compile.stderr.txt'
$testStdout = Join-Path $work 'test.stdout.txt'
$testStderr = Join-Path $work 'test.stderr.txt'
$utf8 = New-Object Text.UTF8Encoding($false)

function Save-OracleResult(
    [string]$Stage,
    [int]$CompilerExit,
    [int]$TestExit
) {
    $result = [ordered]@{
        stage = $Stage
        compiler = $compiler
        test_source = $testSource
        compiler_exit = $CompilerExit
        test_exit = $TestExit
        compile_stdout = $compileStdout
        compile_stderr = $compileStderr
        test_stdout = $testStdout
        test_stderr = $testStderr
    }
    $text = $result | ConvertTo-Json -Depth 4
    [IO.File]::WriteAllText((Join-Path $work 'result.json'), $text, $utf8)
    Write-Output $text
}

$compilerArguments = @(
    $windowsTargetFlags
    '-std=c++17'
    '-O2'
    '-static'
    '-Wall'
    '-Wextra'
    '-Wpedantic'
    '-Werror'
    ('"' + $testSource + '"')
    '-o'
    ('"' + $testExe + '"')
)
$oldPath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $compiler) + ';' + $oldPath
    $compile = Start-Process -FilePath $compiler -ArgumentList $compilerArguments `
        -Wait -PassThru -NoNewWindow -RedirectStandardOutput $compileStdout `
        -RedirectStandardError $compileStderr
    $compilerExit = $compile.ExitCode
    if ($compilerExit -ne 0) {
        $compileError = Get-Content -LiteralPath $compileStderr -Raw -ErrorAction SilentlyContinue
        if ($compileError) { [Console]::Error.WriteLine($compileError) }
        Save-OracleResult 'compile' $compilerExit -1
        $finalExit = $compilerExit
    }
    else {
        $test = Start-Process -FilePath $testExe -Wait -PassThru -NoNewWindow `
            -RedirectStandardOutput $testStdout -RedirectStandardError $testStderr
        $testExit = $test.ExitCode
        if ($testExit -ne 0) {
            $testError = Get-Content -LiteralPath $testStderr -Raw -ErrorAction SilentlyContinue
            if ($testError) { [Console]::Error.WriteLine($testError) }
        }
        Save-OracleResult 'test' $compilerExit $testExit
        $finalExit = $testExit
    }
}
finally {
    $env:PATH = $oldPath
}
exit $finalExit
