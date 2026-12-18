# make_compare_fixture.ps1: disposable folder trees for trying Conqueror's folder compare and duplicate finder.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_compare_fixture.ps1 -Path <folder>
#
# Makes inside <Path> (default %TEMP%\Conqueror-compare-fixture) only:
#   compare\left\, compare\right\  two trees with known differences: added and removed items (files and folders),
#                                  newer on each side, same size with different content, different size with the
#                                  same time, a time difference inside the 2 s tolerance, a file against a folder,
#                                  a renamed file, names that differ only in case, hard links and non-Latin names
#                                  (Cyrillic, Greek, CJK, an emoji, and one name in NFC on the left and in NFD on
#                                  the right)
#   dupes\                         duplicate sets and look-alikes that are not duplicates (same size, same first
#                                  64 KiB, 0-byte files, two names of one file)
#   expected.json                  what the compare (with and without "Compare content") and the duplicate finder
#                                  must show
#
# The script replaces only compare\, dupes\ and expected.json inside <Path>, and gives the same result when it runs
# again (the bytes come from fixed seeds, the times are fixed). Nothing outside <Path> is written. <Path> must be
# under %TEMP%, because the script deletes folders in it. The hard links need NTFS (or ReFS).
#
# expected.json: paths are relative to the fixture folder (roots) or to the compared roots (rows), with forward
# slashes. Each compare row has:
#   path          the relative path (the name of the left item when both sides have one)
#   state         same | left_only | right_only | left_newer | right_newer | different | type, without "Compare
#                 content"
#   stateContent  the same, with "Compare content"
#   why           what the row tests
# Rows of folders that are on both sides are not in the list (the compare walks into them and gives them no row).
# The order of the rows is not significant. "counts" has the number of rows in each state.
# Each duplicate group has size, waste (size * (count - 1)), count, oldest (the file that the first selection
# keeps) and files. When a group has a file with two names (hard links), "files" has one name and "oneOf" has
# both: the finder shows one of them, in "files" and as "oldest". "groups" is in the order of the finder: the largest waste first.
# "notGroups" lists the look-alikes that must not be a group.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-compare-fixture')
)

$ErrorActionPreference = 'Stop'

# The script empties compare\ and dupes\ inside $Path: only ever under %TEMP%.
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
if (-not ([IO.Path]::GetFullPath($Path) + '\').StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "The fixture goes under %TEMP% only ($tempRoot), because the script deletes folders inside -Path. Choose a folder there."
}
New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
$compareDir = Join-Path $Path 'compare'
$dupesDir = Join-Path $Path 'dupes'
foreach ($d in $compareDir, $dupesDir) {
    if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force }
}
$jsonPath = Join-Path $Path 'expected.json'
if (Test-Path -LiteralPath $jsonPath) { Remove-Item -LiteralPath $jsonPath -Force }
$left = Join-Path $compareDir 'left'
$right = Join-Path $compareDir 'right'
foreach ($d in $left, $right, $dupesDir) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

# ---- helpers ---------------------------------------------------------------------------------------------------

# All the times are fixed, so a second run gives the same trees.
$base = [DateTime]::new(2025, 3, 1, 12, 0, 0, [DateTimeKind]::Utc)

# Bytes from a fixed seed (System.Random with a seed gives the same bytes on each run).
function New-Bytes([int]$size, [int]$seed) {
    $b = New-Object byte[] $size
    if ($size -gt 0) { (New-Object System.Random($seed)).NextBytes($b) }
    return , $b
}

# Writes bytes to <root>\<rel> (the folders are made) and sets the last write time (UTC).
function Write-Fixture([string]$root, [string]$rel, [byte[]]$bytes, [DateTime]$time) {
    $file = Join-Path $root $rel
    $dir = Split-Path -Parent $file
    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [IO.File]::WriteAllBytes($file, $bytes)
    [IO.File]::SetLastWriteTimeUtc($file, $time)
}

function Text([string]$s) { return , ([Text.Encoding]::UTF8.GetBytes($s)) }

# A second name (hard link) for an existing file.
function New-HardLink([string]$link, [string]$target) {
    New-Item -ItemType HardLink -Path $link -Value $target | Out-Null
}

function Rel([string]$p) { return $p.Replace('\', '/') }

# Non-Latin names from code points, so this file stays ASCII (Windows PowerShell 5.1 reads it as ANSI).
function Chars([int[]]$codes) { return -join ($codes | ForEach-Object { [char]::ConvertFromUtf32($_) }) }
$cyrOnlyLeft = (Chars 0x0444,0x0430,0x0439,0x043B,0x002D,0x0441,0x043B,0x0435,0x0432,0x0430) + '.txt'   # file-left (Cyrillic)
$greek = (Chars 0x0395,0x03BB,0x03BB,0x03B7,0x03BD,0x03B9,0x03BA,0x03AC) + '.txt'                       # Greek
$cjkFolder = Chars 0x65E5,0x672C,0x8A9E                                                                  # CJK folder
$cjkFile = (Chars 0x30C7,0x30FC,0x30BF) + '.txt'                                                         # CJK file
$emoji = (Chars 0x1F3B5) + ' music.txt'                                                                  # emoji (a surrogate pair)
$cafeNfc = 'caf' + (Chars 0x00E9) + '.txt'                                                               # e with acute: one code point
$cafeNfd = 'cafe' + (Chars 0x0301) + '.txt'                                                              # e and a combining acute
$greekFolder = Chars 0x0395,0x03BB,0x03BB,0x03B7,0x03BD,0x03B9,0x03BA,0x03AC                            # Greek folder
$greekNote = (Chars 0x03C3,0x03B7,0x03BC,0x03B5,0x03AF,0x03C9,0x03C3,0x03B7) + '.txt'
$cyrFolder = Chars 0x0440,0x0443,0x0441,0x0441,0x043A,0x0438,0x0439                                    # Russian folder
$cyrNote = (Chars 0x0437,0x0430,0x043C,0x0435,0x0442,0x043A,0x0430) + '.txt'
$cjkPhotoFolder = Chars 0x65E5,0x672C
$cjkPhoto = (Chars 0x5199,0x771F) + '.jpg'

# ---- compare\left and compare\right ----------------------------------------------------------------------------

$rows = New-Object System.Collections.Generic.List[object]
function Row([string]$rel, [string]$state, [string]$stateContent, [string]$why) {
    $rows.Add([ordered]@{ path = (Rel $rel); state = $state; stateContent = $stateContent; why = $why })
}

$t = $base
$hour = [TimeSpan]::FromHours(1)
$day = [TimeSpan]::FromDays(1)

$b = Text "the same on both sides`r`n"
Write-Fixture $left 'same.txt' $b $t; Write-Fixture $right 'same.txt' $b $t
Row 'same.txt' 'same' 'same' 'same bytes, same time'

$b = Text "one second apart`r`n"
Write-Fixture $left 'same-1s.txt' $b $t; Write-Fixture $right 'same-1s.txt' $b $t.AddSeconds(1)
Row 'same-1s.txt' 'same' 'same' 'same bytes; the times are 1 s apart, inside the 2 s tolerance (FAT)'

Write-Fixture $left 'left-newer.txt' (Text "the left side changed later, and it is longer`r`n") $t.Add($day)
Write-Fixture $right 'left-newer.txt' (Text "the old text`r`n") $t
Row 'left-newer.txt' 'left_newer' 'left_newer' 'different size; the left time is one day later'

Write-Fixture $left 'right-newer.txt' (Text "the old text`r`n") $t
Write-Fixture $right 'right-newer.txt' (Text "the right side changed later`r`n") $t.Add($day)
Row 'right-newer.txt' 'right_newer' 'right_newer' 'different size; the right time is one day later'

Write-Fixture $left 'same-size-different-content.bin' (New-Bytes 4096 101) $t
Write-Fixture $right 'same-size-different-content.bin' (New-Bytes 4096 102) $t
Row 'same-size-different-content.bin' 'same' 'different' 'same size and time, different bytes: only "Compare content" finds it'

Write-Fixture $left 'same-size-left-newer.bin' (New-Bytes 4096 103) $t.Add($hour)
Write-Fixture $right 'same-size-left-newer.bin' (New-Bytes 4096 104) $t
Row 'same-size-left-newer.bin' 'left_newer' 'left_newer' 'same size, different bytes; the left time is one hour later'

Write-Fixture $left 'same-size-same-content-newer.bin' (New-Bytes 4096 105) $t.Add($hour)
Write-Fixture $right 'same-size-same-content-newer.bin' (New-Bytes 4096 105) $t
Row 'same-size-same-content-newer.bin' 'left_newer' 'same' 'same bytes, the left time is one hour later: "Compare content" shows it as the same'

Write-Fixture $left 'different-size-same-time.txt' (Text "short`r`n") $t
Write-Fixture $right 'different-size-same-time.txt' (Text "longer text, same time`r`n") $t
Row 'different-size-same-time.txt' 'different' 'different' 'different size, same time'

Write-Fixture $left 'only-left.txt' (Text "only on the left`r`n") $t
Row 'only-left.txt' 'left_only' 'left_only' 'added on the left (removed on the right)'
Write-Fixture $right 'only-right.txt' (Text "only on the right`r`n") $t
Row 'only-right.txt' 'right_only' 'right_only' 'added on the right (removed on the left)'

Write-Fixture $left 'only-left-folder\a.txt' (Text "a`r`n") $t
Write-Fixture $left 'only-left-folder\sub\b.txt' (Text "b`r`n") $t
Row 'only-left-folder' 'left_only' 'left_only' 'a folder on the left only is one row; its items copy with it'
Write-Fixture $right 'only-right-folder\c.txt' (Text "c`r`n") $t
New-Item -ItemType Directory -Force -Path (Join-Path $right 'only-right-folder\empty') | Out-Null
Row 'only-right-folder' 'right_only' 'right_only' 'a folder on the right only (with an empty folder in it) is one row'
New-Item -ItemType Directory -Force -Path (Join-Path $left 'empty-both') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $right 'empty-both') | Out-Null

Write-Fixture $left 'file-or-folder' (Text "a file on the left`r`n") $t
Write-Fixture $right 'file-or-folder\inside.txt' (Text "a folder on the right`r`n") $t
Row 'file-or-folder' 'type' 'type' 'a file on the left, a folder on the right'

$b = Text "the quarterly report`r`n"
Write-Fixture $left 'notes\report.txt' $b $t
Write-Fixture $right 'notes\report (renamed).txt' $b $t
Row 'notes\report.txt' 'left_only' 'left_only' 'renamed on the right: the compare matches by name, so it is a left-only row'
Row 'notes\report (renamed).txt' 'right_only' 'right_only' 'the renamed file: a right-only row with the same bytes as notes/report.txt'

$b = Text "names that differ only in case`r`n"
Write-Fixture $left 'Readme.TXT' $b $t
Write-Fixture $right 'readme.txt' $b $t
Row 'Readme.TXT' 'same' 'same' 'Readme.TXT and readme.txt: Windows names do not differ by case, so one row (the left name)'

$b = Text "deep`r`n"
Write-Fixture $left 'deep\a\b\c\file.txt' $b $t; Write-Fixture $right 'deep\a\b\c\file.txt' $b $t
Row 'deep\a\b\c\file.txt' 'same' 'same' 'four folders down, the same'
Write-Fixture $left 'deep\a\b\c\changed.txt' (Text "old`r`n") $t
Write-Fixture $right 'deep\a\b\c\changed.txt' (Text "changed later`r`n") $t.Add($day)
Row 'deep\a\b\c\changed.txt' 'right_newer' 'right_newer' 'four folders down, newer on the right'

# Hard links: two names of one file on the left, two separate copies on the right. The compare reads each name as
# a file.
$b = New-Bytes 8192 106
Write-Fixture $left 'links\original.bin' $b $t
New-HardLink (Join-Path $left 'links\second-name.bin') (Join-Path $left 'links\original.bin')
Write-Fixture $right 'links\original.bin' $b $t
Write-Fixture $right 'links\second-name.bin' $b $t
Row 'links\original.bin' 'same' 'same' 'a file with two names (hard link) on the left, a copy on the right'
Row 'links\second-name.bin' 'same' 'same' 'the second name of the same file on the left, a separate copy on the right'

# Non-Latin names.
$b = Text "CJK in a CJK folder`r`n"
Write-Fixture $left (Join-Path $cjkFolder $cjkFile) $b $t; Write-Fixture $right (Join-Path $cjkFolder $cjkFile) $b $t
Row (Join-Path $cjkFolder $cjkFile) 'same' 'same' 'CJK folder and file names, the same'
Write-Fixture $left $greek (Text "Greek, changed later on the left`r`n") $t.Add($day)
Write-Fixture $right $greek (Text "Greek`r`n") $t
Row $greek 'left_newer' 'left_newer' 'a Greek name, newer on the left'
Write-Fixture $left $cyrOnlyLeft (Text "Cyrillic, left only`r`n") $t
Row $cyrOnlyLeft 'left_only' 'left_only' 'a Cyrillic name, on the left only'
Write-Fixture $right $emoji (Text "an emoji name, right only`r`n") $t
Row $emoji 'right_only' 'right_only' 'a name with an emoji (a surrogate pair), on the right only'
$b = Text "the same word, two Unicode forms`r`n"
Write-Fixture $left $cafeNfc $b $t
Write-Fixture $right $cafeNfd $b $t
Row $cafeNfc 'left_only' 'left_only' 'cafe with an acute e in NFC (U+00E9) on the left'
Row $cafeNfd 'right_only' 'right_only' 'the same word in NFD (e + U+0301) on the right: Windows keeps them as two different names'

# ---- dupes -----------------------------------------------------------------------------------------------------

$groups = New-Object System.Collections.Generic.List[object]
$notGroups = New-Object System.Collections.Generic.List[object]

# A 5 MiB pair: the largest waste, so the first group.
$b = New-Bytes (5 * 1024 * 1024) 201
Write-Fixture $dupesDir 'big\video.bin' $b $t
Write-Fixture $dupesDir 'backup\video.bin' $b $t.Add($day)
$groups.Add([ordered]@{ size = $b.Length; count = 2; waste = $b.Length; oldest = 'big/video.bin';
    files = @('big/video.bin', 'backup/video.bin') })

# Three copies of 100 KiB, one in a CJK folder.
$b = New-Bytes (100 * 1024) 202
Write-Fixture $dupesDir 'photos\photo.jpg' $b $t
Write-Fixture $dupesDir 'photos\copy\photo copy.jpg' $b $t.Add($hour)
Write-Fixture $dupesDir (Join-Path $cjkPhotoFolder $cjkPhoto) $b $t.Add($day)
$groups.Add([ordered]@{ size = $b.Length; count = 3; waste = 2 * $b.Length; oldest = 'photos/photo.jpg';
    files = @('photos/photo.jpg', 'photos/copy/photo copy.jpg', (Rel (Join-Path $cjkPhotoFolder $cjkPhoto))) })

# A file with two names (hard link) and one real copy: a group of two. The finder shows one of the two names.
$b = New-Bytes (64 * 1024) 203
Write-Fixture $dupesDir 'links\master.bin' $b $t
New-HardLink (Join-Path $dupesDir 'links\master-link.bin') (Join-Path $dupesDir 'links\master.bin')
Write-Fixture $dupesDir 'links\copy.bin' $b $t.Add($day)
$groups.Add([ordered]@{ size = $b.Length; count = 2; waste = $b.Length; oldest = 'links/master.bin';
    files = @('links/master.bin', 'links/copy.bin'); oneOf = @('links/master.bin', 'links/master-link.bin') })

# The same text with Greek and Cyrillic names.
$b = Text "a note with the same text in two folders`r`n"
Write-Fixture $dupesDir (Join-Path $greekFolder $greekNote) $b $t
Write-Fixture $dupesDir (Join-Path $cyrFolder $cyrNote) $b $t.Add($hour)
$groups.Add([ordered]@{ size = $b.Length; count = 2; waste = $b.Length; oldest = (Rel (Join-Path $greekFolder $greekNote));
    files = @((Rel (Join-Path $greekFolder $greekNote)), (Rel (Join-Path $cyrFolder $cyrNote))) })

# One byte: the smallest file that the finder reads.
$b = Text 'x'
Write-Fixture $dupesDir 'tiny\a.txt' $b $t
Write-Fixture $dupesDir 'tiny\b.txt' $b $t.Add($hour)
$groups.Add([ordered]@{ size = 1; count = 2; waste = 1; oldest = 'tiny/a.txt'; files = @('tiny/a.txt', 'tiny/b.txt') })

# Look-alikes. The same first 64 KiB, a different last byte.
$b = New-Bytes (200 * 1024) 204
Write-Fixture $dupesDir 'look-alikes\same-start-1.bin' $b $t
$b2 = [byte[]]$b.Clone()
$b2[$b2.Length - 1] = [byte](($b2[$b2.Length - 1] + 1) % 256)
Write-Fixture $dupesDir 'look-alikes\same-start-2.bin' $b2 $t
$notGroups.Add([ordered]@{ files = @('look-alikes/same-start-1.bin', 'look-alikes/same-start-2.bin');
    why = 'same size and the same first 64 KiB; the last byte is different' })

Write-Fixture $dupesDir 'look-alikes\same-size-1.bin' (New-Bytes (50 * 1024) 205) $t
Write-Fixture $dupesDir 'look-alikes\same-size-2.bin' (New-Bytes (50 * 1024) 206) $t
$notGroups.Add([ordered]@{ files = @('look-alikes/same-size-1.bin', 'look-alikes/same-size-2.bin');
    why = 'same size, different bytes from the start' })

foreach ($n in 1..3) { Write-Fixture $dupesDir "empty\$n.txt" ([byte[]]@()) $t }
$notGroups.Add([ordered]@{ files = @('empty/1.txt', 'empty/2.txt', 'empty/3.txt'); why = '0-byte files are not shown' })

$b = New-Bytes (32 * 1024) 207
Write-Fixture $dupesDir 'one-file\name-1.bin' $b $t
New-HardLink (Join-Path $dupesDir 'one-file\name-2.bin') (Join-Path $dupesDir 'one-file\name-1.bin')
$notGroups.Add([ordered]@{ files = @('one-file/name-1.bin', 'one-file/name-2.bin');
    why = 'two names (hard links) of one file are one file, not duplicates' })

# ---- expected.json ---------------------------------------------------------------------------------------------

function Count-States([string]$key) {
    $c = [ordered]@{}
    foreach ($s in 'same', 'left_only', 'right_only', 'left_newer', 'right_newer', 'different', 'type') {
        $c[$s] = @($rows | Where-Object { $_[$key] -eq $s }).Count
    }
    return $c
}

$waste = 0
foreach ($g in $groups) { $waste += $g.waste }
$expected = [ordered]@{
    compare = [ordered]@{
        left = 'compare/left'
        right = 'compare/right'
        rows = $rows
        counts = Count-States 'state'
        countsContent = Count-States 'stateContent'
    }
    duplicates = [ordered]@{
        root = 'dupes'
        minSize = 1
        groups = $groups
        waste = $waste
        notGroups = $notGroups
    }
}
$utf8 = New-Object System.Text.UTF8Encoding($false)
$json = ConvertTo-Json -InputObject $expected -Depth 8
[IO.File]::WriteAllText($jsonPath, $json + "`r`n", $utf8)

Write-Output "Compare fixture: $Path"
Write-Output ("  compare: {0} rows; duplicates: {1} groups, {2} look-alikes" -f $rows.Count, $groups.Count, $notGroups.Count)
