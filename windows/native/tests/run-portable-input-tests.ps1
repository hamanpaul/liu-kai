# 在拋棄式環境解開免安裝版並實際打字。會攔截整個桌面的鍵盤，所以不允許在一般電腦執行。
param(
    [Parameter(Mandatory)][string]$Package,
    [Parameter(Mandatory)][string]$OutputDir,
    [Parameter(Mandatory)][string]$Runner
)
$ErrorActionPreference = 'Stop'
$sandbox = $env:USERNAME -ceq 'WDAGUtilityAccount'
$hosted = $env:GITHUB_ACTIONS -ceq 'true' -and $env:RUNNER_ENVIRONMENT -ceq 'github-hosted'
if (-not ($sandbox -or $hosted)) { throw 'Requires Windows Sandbox or a GitHub-hosted runner.' }
$output = (New-Item -ItemType Directory -Force -Path $OutputDir).FullName
# 含空格與中文的路徑，和使用者自己解壓縮的位置相近。
$folder = Join-Path $env:TEMP ("免安裝 " + [guid]::NewGuid().ToString('N'))
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::ExtractToDirectory((Resolve-Path -LiteralPath $Package).Path, $folder)
$portable = @(Get-ChildItem -LiteralPath $folder -Directory)
if ($portable.Count -ne 1) { throw 'Expected one folder in the portable package.' }
Set-WinUserLanguageList en-US -Force
$process = Start-Process -FilePath (Resolve-Path -LiteralPath $Runner).Path -PassThru `
    -ArgumentList "`"$($portable[0].FullName)`"", "`"$output`""
$null = $process.Handle
if (-not $process.WaitForExit(240000)) { $process.Kill(); throw 'Portable input tests timed out.' }
Get-Content -LiteralPath "$output\result.json" -Raw -Encoding UTF8
exit $process.ExitCode
