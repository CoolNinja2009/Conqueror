# make_archive_fixture.ps1: a disposable folder of archives for trying Conqueror's archive manager.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_archive_fixture.ps1 -Path <folder> -SevenZip <7z.exe>
#
# Makes inside <Path> (default %TEMP%\Conqueror-archive-fixture) only:
#   source\    mixed Unicode tree, empty folder, 0-byte file, 20 MB random file, 10-level nested folder
#   archives\  ZIP, 7z, solid 7z, tar.gz, AES-256 7z with encrypted names, AES-256 ZIP,
#              and a 7z split into 5 MB volumes (password: fixture-pass)
#   broken\    a halved 7z, the split 7z with its second volume missing, random bytes named .zip
#   unsafe\    a ZIP with the unsafe entry names and two names that differ only in case, and a tar
#              with a symlink entry pointing to ../../outside
#   expected.json: source file paths and SHA-256, and what each archive should do.
#
# The script replaces only source\, archives\, broken\, unsafe\ and expected.json inside <Path>, and works
# when run twice in the same folder. Nothing outside <Path> is written.
#
# 7-Zip's 7z.exe is required: download 7-Zip from https://www.7-zip.org/download.html and pass its 7z.exe
# with -SevenZip (or put it on PATH and pass its path). Every archive is made with 7-Zip, except the unsafe
# symlink tar, whose one 512-byte header this script writes itself (7-Zip can't add a link it doesn't have).
#
# expected.json paths are relative to the fixture folder with forward slashes. Each archive entry has:
#   path    relative archive path
#   kind    zip, 7z, tar.gz, split-7z or tar
#   expect  opens | needs_password | broken | refuses_entries
#   reason  for broken: truncated, missing second volume, not an archive
#   password when expect is needs_password (fixture-pass); encryptedNames for the 7z header encryption
#   volumes for split archives (relative paths that exist)
#   entries, refused, caseCollision and links for unsafe archives
# needs_password means opening without the password fails or asks for one, and with 'password' it opens and
# matches source\. opens means it opens without a password and extracts to source\.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-archive-fixture'),
    [string]$SevenZip = ''
)

$ErrorActionPreference = 'Stop'

if (-not $SevenZip) {
    throw "7-Zip's 7z.exe is needed to make the archive fixture. Pass -SevenZip <path to 7z.exe>, or download 7-Zip from https://www.7-zip.org/download.html and pass the installed 7z.exe."
}
if (-not (Test-Path -LiteralPath $SevenZip -PathType Leaf)) {
    throw "7z.exe was not found at: $SevenZip. Download 7-Zip from https://www.7-zip.org/download.html and pass its 7z.exe with -SevenZip."
}
$SevenZip = (Resolve-Path -LiteralPath $SevenZip).Path
Add-Type -AssemblyName System.IO.Compression

# The script empties source\, archives\, broken\ and unsafe\ inside $Path: only ever under %TEMP%.
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
if (-not ([IO.Path]::GetFullPath($Path) + '\').StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "The fixture goes under %TEMP% only ($tempRoot), because the script deletes folders inside -Path. Choose a folder there."
}
New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
$sourceDir = Join-Path $Path 'source'
$archivesDir = Join-Path $Path 'archives'
$brokenDir = Join-Path $Path 'broken'
$unsafeDir = Join-Path $Path 'unsafe'
foreach ($d in $sourceDir, $archivesDir, $brokenDir, $unsafeDir) {
    if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}
$jsonPath = Join-Path $Path 'expected.json'
if (Test-Path -LiteralPath $jsonPath) { Remove-Item -LiteralPath $jsonPath -Force }

$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Utf8([string]$file, [string]$text) {
    $dir = Split-Path -Parent $file
    if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    [IO.File]::WriteAllText($file, $text, $utf8)
}

function Invoke-SevenZip([string[]]$zargs) {
    $output = & $SevenZip @zargs 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw ("7z.exe failed with exit code $LASTEXITCODE for: " + ($zargs -join ' ') + "`n" + ($output -join "`n"))
    }
}

# ---- source tree ---------------------------------------------------------------------------------------------

Write-Utf8 (Join-Path $sourceDir 'hello.txt') "hello from the Conqueror archive fixture`r`n"
[IO.File]::WriteAllBytes((Join-Path $sourceDir 'zero.bin'), [byte[]]@())
New-Item -ItemType Directory -Force -Path (Join-Path $sourceDir 'empty folder') | Out-Null

$random = Join-Path $sourceDir 'random-20mb.bin'
$randomBytes = New-Object byte[] (20 * 1024 * 1024)
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($randomBytes) } finally { $rng.Dispose() }
[IO.File]::WriteAllBytes($random, $randomBytes)
$randomBytes = $null

$deepRel = 'nested'
for ($level = 1; $level -le 10; $level++) { $deepRel = Join-Path $deepRel ('d{0:d2}' -f $level) }
$deepDir = Join-Path $sourceDir $deepRel
New-Item -ItemType Directory -Force -Path $deepDir | Out-Null
Write-Utf8 (Join-Path $deepDir 'deep.txt') "ten folders down`r`n"

# Non-Latin names from code points, so this file stays ASCII (Windows PowerShell 5.1 reads it as ANSI).
$cyrFolder = -join ([char[]](0x041F, 0x0430, 0x043F, 0x043A, 0x0430))   # Cyrillic folder
$cyrFile = (-join ([char[]](0x0444, 0x0430, 0x0439, 0x043B))) + '.txt'
$cjkFolder = -join ([char[]](0x65E5, 0x672C, 0x8A9E))                    # CJK folder
$cjkFile = (-join ([char[]](0x6587, 0x4EF6))) + '.txt'
$emojiFolder = [char]::ConvertFromUtf32(0x1F389)
$emojiFile = ([char]::ConvertFromUtf32(0x1F600)) + ' party.txt'
foreach ($rel in $cyrFolder, $cjkFolder, $emojiFolder) {
    New-Item -ItemType Directory -Force -Path (Join-Path $sourceDir $rel) | Out-Null
}
Write-Utf8 (Join-Path $sourceDir (Join-Path $cyrFolder $cyrFile)) "cyrillic content`r`n"
Write-Utf8 (Join-Path $sourceDir (Join-Path $cjkFolder $cjkFile)) "cjk content`r`n"
Write-Utf8 (Join-Path $sourceDir (Join-Path $emojiFolder $emojiFile)) "emoji content`r`n"

# ---- expected source hashes ----------------------------------------------------------------------------------

$files = New-Object System.Collections.ArrayList
Get-ChildItem -LiteralPath $sourceDir -Recurse -File -Force | Sort-Object FullName | ForEach-Object {
    $rel = $_.FullName.Substring($sourceDir.Length + 1).Replace('\', '/')
    $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    [void]$files.Add([ordered]@{ path = $rel; sha256 = $hash })
}

# ---- archives made with 7-Zip --------------------------------------------------------------------------------

Push-Location -LiteralPath $sourceDir
try {
    Invoke-SevenZip -zargs @('a', '-tzip', '-mx=1', '-y', '..\archives\fixture.zip', '*')
    Invoke-SevenZip -zargs @('a', '-t7z', '-mx=1', '-ms=off', '-y', '..\archives\fixture.7z', '*')
    Invoke-SevenZip -zargs @('a', '-t7z', '-mx=1', '-ms=on', '-y', '..\archives\solid.7z', '*')
    Invoke-SevenZip -zargs @('a', '-t7z', '-mx=1', '-ms=off', '-y', '-pfixture-pass', '-mhe=on',
        '..\archives\encrypted.7z', '*')
    Invoke-SevenZip -zargs @('a', '-tzip', '-mx=1', '-y', '-pfixture-pass', '-mem=AES256',
        '..\archives\encrypted.zip', '*')
    Invoke-SevenZip -zargs @('a', '-t7z', '-mx=1', '-ms=off', '-v5m', '-y', '..\archives\split.7z', '*')
    # A small 7z archive to cut in half for the truncated case.
    Invoke-SevenZip -zargs @('a', '-t7z', '-mx=1', '-ms=off', '-y', '..\broken\truncated.7z', 'hello.txt')
} finally { Pop-Location }

Push-Location -LiteralPath $sourceDir
try {
    Invoke-SevenZip -zargs @('a', '-ttar', '-y', '..\archives\fixture.tar', '*')
} finally { Pop-Location }
Push-Location -LiteralPath $archivesDir
try {
    Invoke-SevenZip -zargs @('a', '-tgzip', '-mx=1', '-y', 'fixture.tar.gz', 'fixture.tar')
} finally { Pop-Location }
Remove-Item -LiteralPath (Join-Path $archivesDir 'fixture.tar') -Force

# ---- broken archives -----------------------------------------------------------------------------------------

$truncated = Join-Path $brokenDir 'truncated.7z'
$whole = [IO.File]::ReadAllBytes($truncated)
if ($whole.Length -lt 2) { throw "The small 7z archive was too short to truncate: $truncated" }
$half = New-Object byte[] ([int]($whole.Length / 2))
[Array]::Copy($whole, $half, $half.Length)
[IO.File]::WriteAllBytes($truncated, $half)

$splitVolumes = @(Get-ChildItem -LiteralPath $archivesDir -Filter 'split.7z.*' -File | Sort-Object Name)
if ($splitVolumes.Count -lt 2) { throw 'The split 7z did not produce at least two volumes.' }
foreach ($v in $splitVolumes) {
    $suffix = $v.Name.Substring('split.7z'.Length)
    if ($suffix -eq '.002') { continue }
    Copy-Item -LiteralPath $v.FullName -Destination (Join-Path $brokenDir ('split-missing.7z' + $suffix))
}

$randomZip = New-Object byte[] 4096
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($randomZip) } finally { $rng.Dispose() }
[IO.File]::WriteAllBytes((Join-Path $brokenDir 'random.zip'), $randomZip)

# ---- unsafe archives -----------------------------------------------------------------------------------------

$unsafeZip = Join-Path $unsafeDir 'unsafe.zip'
$unsafeEntries = @(
    '..\evil.txt',
    'a/../../evil.txt',
    'C:\evil.txt',
    '/evil.txt',
    'CON.txt',
    'a:stream.txt',
    'name.',
    'Case.txt',
    'case.txt'
)
$refusedEntries = @(
    '..\evil.txt',
    'a/../../evil.txt',
    'C:\evil.txt',
    '/evil.txt',
    'CON.txt',
    'a:stream.txt',
    'name.'
)
$stream = [IO.File]::Open($unsafeZip, [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite)
try {
    $zip = New-Object System.IO.Compression.ZipArchive($stream, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $unsafeEntries) {
            $entry = $zip.CreateEntry($name)
            $es = $entry.Open()
            try {
                $bytes = $utf8.GetBytes("unsafe entry: $name")
                $es.Write($bytes, 0, $bytes.Length)
            } finally { $es.Dispose() }
        }
    } finally { $zip.Dispose() }
} finally { $stream.Dispose() }

# A tar holding one symbolic link, link.txt -> ../../outside: a ustar header (type 2) and the two empty
# blocks that end an archive.
$header = New-Object byte[] 512
function Set-Field([int]$at, [int]$len, [string]$text) {
    $b = [Text.Encoding]::ASCII.GetBytes($text)
    [Array]::Copy($b, 0, $header, $at, [Math]::Min($b.Length, $len))
}
Set-Field 0 100 'link.txt'
Set-Field 100 8 "0000777`0"
Set-Field 108 8 "0000000`0"
Set-Field 116 8 "0000000`0"
Set-Field 124 12 "00000000000`0"
Set-Field 136 12 "00000000000`0"
Set-Field 148 8 '        '
Set-Field 156 1 '2'
Set-Field 157 100 '../../outside'
Set-Field 257 6 "ustar`0"
Set-Field 263 2 '00'
$sum = 0
foreach ($x in $header) { $sum += $x }
Set-Field 148 8 ([Convert]::ToString($sum, 8).PadLeft(6, '0') + "`0 ")
$linkTar = Join-Path $unsafeDir 'link.tar'
$all = New-Object byte[] (512 * 3)
[Array]::Copy($header, 0, $all, 0, 512)
[IO.File]::WriteAllBytes($linkTar, $all)

# ---- expected.json -------------------------------------------------------------------------------------------

$splitRel = @($splitVolumes | ForEach-Object { 'archives/' + $_.Name })
$brokenVolumes = @(Get-ChildItem -LiteralPath $brokenDir -Filter 'split-missing.7z.*' -File | Sort-Object Name |
    ForEach-Object { 'broken/' + $_.Name })

$archives = New-Object System.Collections.ArrayList
[void]$archives.Add([ordered]@{ path = 'archives/fixture.zip'; kind = 'zip'; expect = 'opens' })
[void]$archives.Add([ordered]@{ path = 'archives/fixture.7z'; kind = '7z'; expect = 'opens' })
[void]$archives.Add([ordered]@{ path = 'archives/solid.7z'; kind = '7z'; expect = 'opens'; solid = $true })
[void]$archives.Add([ordered]@{ path = 'archives/fixture.tar.gz'; kind = 'tar.gz'; expect = 'opens' })
[void]$archives.Add([ordered]@{ path = 'archives/encrypted.7z'; kind = '7z'; expect = 'needs_password';
    password = 'fixture-pass'; encryptedNames = $true })
[void]$archives.Add([ordered]@{ path = 'archives/encrypted.zip'; kind = 'zip'; expect = 'needs_password';
    password = 'fixture-pass'; encryptedNames = $false })
[void]$archives.Add([ordered]@{ path = 'archives/split.7z.001'; kind = 'split-7z'; expect = 'opens';
    volumes = $splitRel })
[void]$archives.Add([ordered]@{ path = 'broken/truncated.7z'; kind = '7z'; expect = 'broken'; reason = 'truncated' })
[void]$archives.Add([ordered]@{ path = 'broken/split-missing.7z.001'; kind = 'split-7z'; expect = 'broken';
    reason = 'missing second volume'; missing = 'broken/split-missing.7z.002'; volumes = $brokenVolumes })
[void]$archives.Add([ordered]@{ path = 'broken/random.zip'; kind = 'zip'; expect = 'broken'; reason = 'not an archive' })
[void]$archives.Add([ordered]@{ path = 'unsafe/unsafe.zip'; kind = 'zip'; expect = 'refuses_entries';
    entries = $unsafeEntries; refused = $refusedEntries; caseCollision = @('Case.txt', 'case.txt') })
[void]$archives.Add([ordered]@{ path = 'unsafe/link.tar'; kind = 'tar'; expect = 'refuses_entries';
    entries = @('link.txt'); refused = @('link.txt');
    links = @([ordered]@{ path = 'link.txt'; target = '../../outside' }) })

$expected = [ordered]@{
    password = 'fixture-pass'
    files = @($files)
    archives = @($archives)
}
$json = ConvertTo-Json -InputObject $expected -Depth 8
[IO.File]::WriteAllText($jsonPath, $json + "`r`n", $utf8)
"Made archive fixture in $Path ($($files.Count) source files, $($archives.Count) archives)"
