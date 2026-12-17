# make_preview_fixture.ps1: a disposable folder for testing the editor preview of all text files.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_preview_fixture.ps1 [-Path <folder>]
#
# Makes <Path> (default %TEMP%\Conqueror-preview-fixture). It calls make_text_fixture.ps1 for <Path>\text (with a
# large file of 40 MB), then adds text files with names that the name lists do not know, binary files, a long
# line, a 40 MB log, a picture, a program, an archive and an empty folder. It writes expected.json: for each
# name, "editor" or "classic". Nothing outside <Path> is touched.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-preview-fixture')
)

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
& (Join-Path $PSScriptRoot 'make_text_fixture.ps1') -Path (Join-Path $Path 'text') -LargeMB 40 | Out-Null

$expected = [ordered]@{}
$utf8 = New-Object System.Text.UTF8Encoding($false)

function Add-Text([string]$name, [string]$kind = 'editor') {
    $body = "line one of $name`nline two`n  indented line three`n"
    [IO.File]::WriteAllText((Join-Path $Path $name), $body, $utf8)
    $expected[$name] = $kind
}
function Add-Binary([string]$name, [string]$kind = 'classic') {
    $b = New-Object byte[] 4096
    (New-Object Random 7).NextBytes($b)
    $b[0] = 0; $b[100] = 0; $b[2000] = 0
    [IO.File]::WriteAllBytes((Join-Path $Path $name), $b)
    $expected[$name] = $kind
}

foreach ($n in 'LICENSE', 'Makefile', 'Dockerfile', '.gitignore', '.editorconfig', '.env',
              'app.vue', 'app.svelte', 'index.php', 'tool.rb', 'main.swift', 'build.gradle', 'dir.props',
              'proj.vcxproj', 'all.sln', 'film.srt', 'paper.tex', 'fix.diff', 'fix.patch',
              'model.obj', 'table.dat', 'notes.unknownext') { Add-Text $n }

Add-Binary 'blob.bin'
Add-Binary 'blob'
Add-Binary 'fake.txt'

[IO.File]::WriteAllText((Join-Path $Path 'min.js'), ('var a=1;' * 12500), $utf8)
$expected['min.js'] = 'editor'

$big = Join-Path $Path 'big.log'
$line = ('2026-12-17 12:00:00 INFO the quick brown fox jumps over the lazy dog ' * 1) + "`n"
$fs = [IO.File]::Create($big)
try {
    $bytes = $utf8.GetBytes($line)
    $count = [int](40MB / $bytes.Length)
    for ($i = 0; $i -lt $count; $i++) { $fs.Write($bytes, 0, $bytes.Length) }
} finally { $fs.Dispose() }
$expected['big.log'] = 'editor'

Add-Type -AssemblyName System.Drawing
$bmp = New-Object System.Drawing.Bitmap 64, 64
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::SteelBlue)
$g.Dispose()
$bmp.Save((Join-Path $Path 'pic.png'), [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
$expected['pic.png'] = 'classic'

Copy-Item -LiteralPath (Join-Path $env:WINDIR 'System32\where.exe') -Destination (Join-Path $Path 'tool.exe') -Force
$expected['tool.exe'] = 'classic'

$zip = Join-Path $Path 'pack.zip'
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -LiteralPath (Join-Path $Path 'LICENSE'), (Join-Path $Path 'Makefile'), (Join-Path $Path 'app.vue'),
    (Join-Path $Path 'film.srt'), (Join-Path $Path 'notes.unknownext'), (Join-Path $Path 'blob') -DestinationPath $zip
$expected['pack.zip'] = 'classic'

New-Item -ItemType Directory -Force -Path (Join-Path $Path 'empty folder') | Out-Null
$expected['empty folder'] = 'classic'

$expected | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Path 'expected.json') -Encoding UTF8
Write-Host "Preview fixture: $Path"
