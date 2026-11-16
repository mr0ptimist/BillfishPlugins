#requires -Version 7.3
param([ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+(-[a-z0-9.]+)?$')][string]$Version = '0.1.0-preview')
$ErrorActionPreference = 'Stop'
$files = @('install.ps1', 'restore.ps1', 'Panel.qml', 'qmldir', '_generate/bookmarks.dll', '_doc/distribution.md')
if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'LICENSE')) { $files += 'LICENSE' }
foreach ($name in $files) {
    if (!(Test-Path -LiteralPath (Join-Path $PSScriptRoot $name))) { throw "Missing release input: $name" }
}
$archive = Join-Path $PSScriptRoot "_generate/BillfishBookmarks-$Version-win-x64.zip"
if (Test-Path -LiteralPath $archive) { throw 'Archive already exists; choose a new version or move the old archive.' }
$zip = [IO.Compression.ZipFile]::Open($archive, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($name in $files) {
        [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, (Join-Path $PSScriptRoot $name), $name, [IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
    foreach ($action in @{'Install.cmd'='install.ps1'; 'Uninstall.cmd'='restore.ps1'}.GetEnumerator()) {
        $entry = $zip.CreateEntry($action.Key)
        $writer = [IO.StreamWriter]::new($entry.Open(), [Text.Encoding]::ASCII)
        try {
            $writer.Write("@echo off`r`nwhere pwsh >nul 2>nul`r`nif errorlevel 1 (`r`n echo Install PowerShell 7.3 or newer first: https://aka.ms/powershell-release?tag=stable`r`n pause`r`n exit /b 1`r`n)`r`npwsh -NoProfile -File `"%~dp0$($action.Value)`" %*`r`npause`r`n")
        } finally { $writer.Dispose() }
    }
} finally { $zip.Dispose() }
$hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $([IO.Path]::GetFileName($archive))" | Set-Content -LiteralPath "$archive.sha256" -Encoding ascii
Write-Output "Release candidate: $archive"
Write-Output 'Review license and release build before publishing. Package excludes all Billfish original files, backups, and user data.'
