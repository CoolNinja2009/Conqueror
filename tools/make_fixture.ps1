# make_fixture.ps1: a disposable folder for trying BareSplorer on large and awkward listings.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_fixture.ps1 [-Count 100000] [-Path <folder>] [-Variety]
#
# Makes <Path> (default %TEMP%\BareSplorer-fixture) with -Count empty files whose names mix numbers
# (natural order: "file 2" before "file 10"), case, spaces, non-Latin text and many extensions, plus a
# few folders: empty, nested, and one per letter. Nothing outside <Path> is touched. Delete the folder
# when done. -Variety also adds a "Variety" folder with Cyrillic, CJK and emoji names, a hard link, a
# read-only file and a 40-level nested chain. Safe to run twice in the same folder.
param([int]$Count = 100000, [string]$Path = (Join-Path $env:TEMP 'BareSplorer-fixture'), [switch]$Variety)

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

if ($Variety) {
    $vdir = Join-Path $Path 'Variety'
    New-Item -ItemType Directory -Force -Path $vdir | Out-Null

    # Explicit non-Latin names, built from code points so this file stays ASCII.
    $cyrFolder = -join ([char[]](0x041F, 0x0430, 0x043F, 0x043A, 0x0430))                    # folder name
    $cyrFile = (-join ([char[]](0x043E, 0x0442, 0x0447, 0x0451, 0x0442))) + '.txt'
    $cjkFolder = -join ([char[]](0x65E5, 0x672C, 0x8A9E))
    $cjkFile = (-join ([char[]](0x6771, 0x4EAC))) + '.txt'
    $emojiFolder = [char]::ConvertFromUtf32(0x1F389)
    $emojiFile = ([char]::ConvertFromUtf32(0x1F600)) + ' party.txt'
    foreach ($d in $cyrFolder, $cjkFolder, $emojiFolder) {
        New-Item -ItemType Directory -Force -Path (Join-Path $vdir $d) | Out-Null
    }
    [IO.File]::Create((Join-Path $vdir (Join-Path $cyrFolder $cyrFile))).Dispose()
    [IO.File]::Create((Join-Path $vdir (Join-Path $cjkFolder $cjkFile))).Dispose()
    [IO.File]::Create((Join-Path $vdir $emojiFile)).Dispose()

    # A hard link, a read-only file, and a chain 40 folders deep. All inside <Path> (same volume).
    $linkSource = Join-Path $vdir 'hard link source.txt'
    $link = Join-Path $vdir 'hard link.txt'
    [IO.File]::WriteAllText($linkSource, "two names, one file`r`n")
    if (Test-Path -LiteralPath $link) { Remove-Item -LiteralPath $link -Force }
    New-Item -ItemType HardLink -Path $link -Target $linkSource | Out-Null

    $readOnly = Join-Path $vdir 'read only.txt'
    if (Test-Path -LiteralPath $readOnly) { Set-ItemProperty -LiteralPath $readOnly -Name IsReadOnly -Value $false }
    [IO.File]::Create($readOnly).Dispose()
    Set-ItemProperty -LiteralPath $readOnly -Name IsReadOnly -Value $true

    $deep = $vdir
    for ($level = 1; $level -le 40; $level++) { $deep = Join-Path $deep ('d{0:d2}' -f $level) }
    New-Item -ItemType Directory -Force -Path $deep | Out-Null
    [IO.File]::Create((Join-Path $deep 'bottom.txt')).Dispose()

    "Made variety items in $vdir"
}
