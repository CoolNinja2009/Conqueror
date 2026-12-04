# make_fixture.ps1: a disposable folder for trying BareSplorer on large and awkward listings.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_fixture.ps1 [-Count 100000] [-Path <folder>]
#
# Makes <Path> (default %TEMP%\BareSplorer-fixture) with -Count empty files whose names mix numbers
# (natural order: "file 2" before "file 10"), case, spaces, non-Latin text and many extensions, plus a
# few folders: empty, nested, and one per letter. Nothing outside <Path> is touched. Delete the folder
# when done.
param([int]$Count = 100000, [string]$Path = (Join-Path $env:TEMP 'BareSplorer-fixture'))

$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $Path | Out-Null
$big = Join-Path $Path 'big'
New-Item -ItemType Directory -Force -Path $big | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Path 'Empty folder') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $Path 'Nested\Deeper\Deepest') | Out-Null
foreach ($c in [char[]]'ABCDEFGHIJ') { New-Item -ItemType Directory -Force -Path (Join-Path $Path "Folder $c") | Out-Null }

$ext = 'txt', 'jpg', 'png', 'docx', 'xlsx', 'pdf', 'mp3', 'mp4', 'zip', 'c', 'h', 'md', 'json', 'log'
# Non-Latin stems from code points, so this file stays ASCII (Windows PowerShell 5.1 reads it as ANSI).
$resume = 'R' + [char]0x00E9 + 'sum' + [char]0x00E9
$data = -join ([char[]](0x30C7, 0x30FC, 0x30BF))
$file = -join ([char[]](0x0444, 0x0430, 0x0439, 0x043B))
$stem = 'report', 'Photo', 'track', 'notes', 'IMG', 'draft', $resume, $data, $file, 'build output'
$sw = [Diagnostics.Stopwatch]::StartNew()
for ($i = 1; $i -le $Count; $i++) {
    $name = '{0} {1}.{2}' -f $stem[$i % $stem.Count], $i, $ext[$i % $ext.Count]
    [IO.File]::Create((Join-Path $big $name)).Dispose()
}
"Made $Count files in $big in $([int]$sw.Elapsed.TotalSeconds) s"
