param([string]$InstallPath = 'C:/Program Files/Billfish')
$ErrorActionPreference = 'Stop'
if (Get-Process -Name 'Billfish' -ErrorAction SilentlyContinue) { throw 'Close Billfish before restoring.' }
$backup = Join-Path $PSScriptRoot '_generate/bfright.original.dll'
$expected = '645091e7584e3a317d51fc687aa673e068470da0173a5906762e50e53d0a224d'
if ((Get-FileHash -LiteralPath $backup -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { throw 'Original backup hash mismatch.' }
$target = Join-Path $InstallPath 'ui_plugins/bfright.dll'
$current = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
if ($current -ne $expected) {
    $installed = Get-Content -LiteralPath (Join-Path $PSScriptRoot '_generate/installed.json') -Raw | ConvertFrom-Json
    if ($current -ne $installed.patchedSha256) { throw 'Unknown DLL version; refusing to overwrite.' }
}
Copy-Item -LiteralPath $backup -Destination $target
if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { throw 'Restore verification failed.' }
Write-Output 'Original Billfish DLL restored. Bookmark files are retained.'
