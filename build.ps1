param(
    [Parameter(Mandatory)][string]$Qt,
    [Parameter(Mandatory)][string]$VcVars,
    [switch]$Diagnostics
)
$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath (Join-Path $Qt 'bin/qmake.exe'))) { throw 'Qt qmake.exe not found.' }
if (!(Test-Path -LiteralPath $VcVars)) { throw 'vcvars64.bat not found.' }
New-Item -ItemType Directory -Force -Path (Join-Path $PSScriptRoot '_generate') | Out-Null
Push-Location (Join-Path $PSScriptRoot '_generate')
try {
    $config = if ($Diagnostics) { 'CONFIG+=diagnostics' } else { 'CONFIG-=diagnostics' }
    $command = '"{0}" >nul && "{1}" ../bookmarks.pro {2} && nmake /nologo /A' -f $VcVars, (Join-Path $Qt 'bin/qmake.exe'), $config
    & $env:ComSpec /d /s /c $command
    if ($LASTEXITCODE -ne 0) { throw 'C++ build failed' }
} finally {
    Pop-Location
}
