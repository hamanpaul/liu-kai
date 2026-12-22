# Every shipped native binary: small code, no symbol table, no unused sections.
@(& (Join-Path $PSScriptRoot 'windows-target-flags.ps1')) +
    @('-std=c++17', '-Os', '-s', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-static')
