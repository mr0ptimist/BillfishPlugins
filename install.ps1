#requires -Version 7.3
param([string]$InstallPath = 'C:/Program Files/Billfish', [switch]$BuildOnly)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path (Join-Path $PSScriptRoot '_generate') | Out-Null
$hostHashes = @{
    'Billfish.exe' = '47abf9bf0464d88c1ca259965bbdd00165317fbf1fea8308c339c548c405c24f'
    'ui_plugins/preview.dll' = '962947229e0e76ae1b882fb3d86308b8dc7e38b7cf51ccb4173e588e0e69021d'
}
foreach ($entry in $hostHashes.GetEnumerator()) {
    if ((Get-FileHash -LiteralPath (Join-Path $InstallPath $entry.Key) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry.Value) { throw "Unsupported Billfish file: $($entry.Key)" }
}
$expected = '645091e7584e3a317d51fc687aa673e068470da0173a5906762e50e53d0a224d'
$target = Join-Path $InstallPath 'ui_plugins/bfright.dll'
$backup = Join-Path $PSScriptRoot '_generate/bfright.original.dll'
$manifestPath = Join-Path $PSScriptRoot '_generate/installed.json'
$currentHash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant()
if ($currentHash -ne $expected) {
    if (!(Test-Path -LiteralPath $manifestPath)) { throw 'Unknown Billfish DLL; refusing to patch.' }
    $installed = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    if ($currentHash -ne $installed.patchedSha256) { throw 'Installed DLL does not match this patch or original version.' }
}
if (!(Test-Path -LiteralPath $backup)) {
    if ($currentHash -ne $expected) { throw 'Original backup missing.' }
    Copy-Item -LiteralPath $target -Destination $backup
}
if ((Get-FileHash -LiteralPath $backup -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { throw 'Backup hash mismatch.' }
[byte[]]$bytes = [IO.File]::ReadAllBytes($backup)
$offset = 0x35a9b
$capacity = 2974
$inputStream = [IO.MemoryStream]::new($bytes, $offset + 4, $capacity - 4)
$zlib = [IO.Compression.ZLibStream]::new($inputStream, [IO.Compression.CompressionMode]::Decompress)
$reader = [IO.StreamReader]::new($zlib, [Text.Encoding]::UTF8)
$qml = $reader.ReadToEnd()
$reader.Dispose()
$qml = (($qml -split "`r?`n" | Where-Object { $_.Trim() -and !$_.TrimStart().StartsWith('//') } | ForEach-Object { $_.Trim() }) -join "`n")
$mount = @'
Item {
id: bookmarkHost
Layout.fillWidth: true
Layout.topMargin: 12
Layout.leftMargin: left_margin
Layout.rightMargin: right_margin
implicitHeight: childrenRect.height
Component.onCompleted: {
try { Qt.createQmlObject('import QtQuick 2.12; import BillfishBookmarks 1.0; BookmarkPanel {fileData: file_data}', bookmarkHost, 'BillfishBookmarks') }
catch(error) { console.warn('BillfishBookmarks unavailable: '+error) }
}
}
BfUrlControl
'@
if (($qml | Select-String -Pattern '\bBfUrlControl\b' -AllMatches).Matches.Count -ne 1) { throw 'QML mount anchor is ambiguous.' }
$qml = $qml.Replace('BfUrlControl', $mount)
[byte[]]$raw = [Text.Encoding]::UTF8.GetBytes($qml)
$outputStream = [IO.MemoryStream]::new()
$compressor = [IO.Compression.ZLibStream]::new($outputStream, [IO.Compression.CompressionLevel]::SmallestSize, $true)
$compressor.Write($raw, 0, $raw.Length)
$compressor.Dispose()
[byte[]]$compressed = $outputStream.ToArray()
if ($compressed.Length + 4 -gt $capacity) { throw 'QML exceeds reserved resource space.' }
[Array]::Clear($bytes, $offset, $capacity)
[byte[]]$lengthBytes = [BitConverter]::GetBytes([uint32]($compressed.Length + 4))
[Array]::Reverse($lengthBytes)
[Array]::Copy($lengthBytes, 0, $bytes, $offset - 4, 4)
$lengthBytes = [BitConverter]::GetBytes([uint32]$raw.Length)
[Array]::Reverse($lengthBytes)
[Array]::Copy($lengthBytes, 0, $bytes, $offset, 4)
[Array]::Copy($compressed, 0, $bytes, $offset + 4, $compressed.Length)
$resourceTime = [BitConverter]::GetBytes([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds())
[Array]::Reverse($resourceTime)
[Array]::Copy($resourceTime, 0, $bytes, 0x3835c, 8) # 更新资源时间，避免继续使用原页面的 QML 缓存。
$staged = Join-Path $PSScriptRoot '_generate/bfright.patched.dll'
[IO.File]::WriteAllBytes($staged, $bytes)
[IO.File]::WriteAllText((Join-Path $PSScriptRoot '_generate/BfVideoFile.patched.qml'), $qml, [Text.UTF8Encoding]::new($false))
$patchHash = (Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output "Resource patch prepared: $($compressed.Length + 4)/$capacity bytes; SHA256=$patchHash"
if ($BuildOnly) { return }
if (Get-Process -Name 'Billfish' -ErrorAction SilentlyContinue) { throw 'Close Billfish before installing.' }
$pluginDir = Join-Path $InstallPath 'BillfishBookmarks'
New-Item -ItemType Directory -Force -Path $pluginDir | Out-Null
try {
Copy-Item -LiteralPath (Join-Path $PSScriptRoot '_generate/bookmarks.dll') -Destination (Join-Path $pluginDir 'bookmarks.dll')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Panel.qml') -Destination (Join-Path $pluginDir 'Panel.qml')
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'qmldir') -Destination (Join-Path $pluginDir 'qmldir')
Copy-Item -LiteralPath $staged -Destination $target
if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant() -ne $patchHash) { throw 'Installed patch verification failed.' }
@{ installPath=$InstallPath; originalSha256=$expected; patchedSha256=$patchHash; installedAt=(Get-Date).ToString('o') } | ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding utf8
} catch {
    Copy-Item -LiteralPath $backup -Destination $target
    if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expected) { throw 'Install failed and original DLL recovery could not be verified. Keep Billfish closed.' }
    throw
}
Write-Output 'Billfish bookmark module installed.'
