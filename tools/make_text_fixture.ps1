# make_text_fixture.ps1: a disposable folder of text files for testing Conqueror's code editor.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_text_fixture.ps1 [-Path <folder>] [-LargeMB <n>]
#
# Makes <Path> (default %TEMP%\Conqueror-text-fixture) with: UTF-8 with and without a BOM, UTF-16 LE and BE
# (with a BOM), UTF-16 LE without a BOM, ANSI (Windows-1252), CRLF, LF, CR and mixed line endings, a file
# with no line break at the end, an empty file, a file with a NUL byte, a binary file named .txt, files
# with Cyrillic, CJK and emoji names, and a large file of <LargeMB> MB (default 500; 0 skips it).
# It writes expected.json with each file's relative name, size, SHA-256, encoding, BOM, line endings and
# whether the editor must show it in the hex view. Nothing outside <Path> is touched. Running it twice in
# the same folder works; the large file is made again only when its size is wrong.
#
# Non-Latin text is made from code points, so this file stays ASCII and PowerShell 5.1 reads it correctly.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-text-fixture'),
    [int]$LargeMB = 500
)

$ErrorActionPreference = 'Stop'

if ($LargeMB -lt 0) { throw '-LargeMB must be 0 or more.' }

New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
$expected = New-Object System.Collections.ArrayList

function U([int[]]$cps) {
    $sb = New-Object System.Text.StringBuilder
    foreach ($c in $cps) { [void]$sb.Append([char]::ConvertFromUtf32($c)) }
    $sb.ToString()
}

$cyr   = U @(0x041F, 0x0440, 0x0438, 0x0432, 0x0435, 0x0442)          # Privet
$cjk   = U @(0x6587, 0x4EF6, 0x7F16, 0x8F91)                          # wenjian bianji
$emoji = U @(0x1F600, 0x1F4C4)
$eacute = U @(0x00E9)
$euro   = U @(0x20AC)

$sample = @(
    'int main(void) {',
    "    /* caf$eacute costs 3 $euro */",
    "    const char *s = `"$cyr $cjk $emoji`";",
    '    return 0;',
    '}'
)
$latinSample = @(
    'int main(void) {',
    "    /* caf$eacute costs 3 $euro */",
    '    return 0;',
    '}'
)

function Get-Sha256([string]$file) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $fs = [IO.File]::OpenRead($file)
    try { ($sha.ComputeHash($fs) | ForEach-Object { $_.ToString('x2') }) -join '' }
    finally { $fs.Dispose(); $sha.Dispose() }
}

function Add-Expected([string]$rel, [string]$encoding, [bool]$bom, [string]$eol, [bool]$hex, [bool]$hash = $true) {
    $full = Join-Path $Path $rel
    $len = (Get-Item -LiteralPath $full).Length
    $h = $null
    if ($hash) { $h = Get-Sha256 $full }
    [void]$expected.Add([ordered]@{
        name = $rel; size = $len; sha256 = $h; encoding = $encoding; bom = $bom
        line_endings = $eol; hex_view = $hex
    })
}

function Write-Bytes([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $Path $rel
    $dir = Split-Path -Parent $full
    if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    if (Test-Path -LiteralPath $full) { Set-ItemProperty -LiteralPath $full -Name IsReadOnly -Value $false }
    [IO.File]::WriteAllBytes($full, $bytes)
}

function Write-Text([string]$rel, [string[]]$lines, [string]$eol, [Text.Encoding]$enc, [bool]$bom, [bool]$finalEol = $true) {
    $text = $lines -join $eol
    if ($finalEol) { $text += $eol }
    $body = $enc.GetBytes($text)
    if ($bom) { $body = $enc.GetPreamble() + $body }
    Write-Bytes $rel $body
}

$utf8    = New-Object System.Text.UTF8Encoding($false)
$utf8bom = New-Object System.Text.UTF8Encoding($true)
$utf16le = New-Object System.Text.UnicodeEncoding($false, $true)
$utf16be = New-Object System.Text.UnicodeEncoding($true, $true)
$ansi    = [Text.Encoding]::GetEncoding(1252)

# Encodings.
Write-Text 'encoding\utf8-no-bom.c'   $sample "`r`n" $utf8 $false
Add-Expected 'encoding\utf8-no-bom.c' 'utf-8' $false 'crlf' $false
Write-Text 'encoding\utf8-bom.c'      $sample "`r`n" $utf8bom $true
Add-Expected 'encoding\utf8-bom.c' 'utf-8' $true 'crlf' $false
Write-Text 'encoding\utf16le-bom.txt' $sample "`r`n" $utf16le $true
Add-Expected 'encoding\utf16le-bom.txt' 'utf-16le' $true 'crlf' $false
Write-Text 'encoding\utf16be-bom.txt' $sample "`r`n" $utf16be $true
Add-Expected 'encoding\utf16be-bom.txt' 'utf-16be' $true 'crlf' $false
Write-Text 'encoding\utf16le-no-bom.txt' $latinSample "`r`n" $utf16le $false
Add-Expected 'encoding\utf16le-no-bom.txt' 'utf-16le' $false 'crlf' $false
Write-Text 'encoding\ansi-1252.txt'   $latinSample "`r`n" $ansi $false
Add-Expected 'encoding\ansi-1252.txt' 'windows-1252' $false 'crlf' $false
Write-Text 'encoding\ascii-only.txt'  @('plain ASCII text', 'second line') "`r`n" $utf8 $false
Add-Expected 'encoding\ascii-only.txt' 'ascii' $false 'crlf' $false
Write-Bytes 'encoding\empty.txt' ([byte[]]@())
Add-Expected 'encoding\empty.txt' 'utf-8' $false 'none' $false

# Line endings.
Write-Text 'eol\crlf.txt' $sample "`r`n" $utf8 $false
Add-Expected 'eol\crlf.txt' 'utf-8' $false 'crlf' $false
Write-Text 'eol\lf.txt'   $sample "`n" $utf8 $false
Add-Expected 'eol\lf.txt' 'utf-8' $false 'lf' $false
Write-Text 'eol\cr.txt'   $sample "`r" $utf8 $false
Add-Expected 'eol\cr.txt' 'utf-8' $false 'cr' $false
$mixed = "line one (CRLF)`r`nline two (LF)`nline three (CR)`rline four (CRLF)`r`nline five (LF)`n"
Write-Bytes 'eol\mixed.txt' $utf8.GetBytes($mixed)
Add-Expected 'eol\mixed.txt' 'utf-8' $false 'mixed' $false
Write-Text 'eol\no-final-eol.txt' $sample "`r`n" $utf8 $false $false
Add-Expected 'eol\no-final-eol.txt' 'utf-8' $false 'crlf' $false

# Binary content.
Write-Bytes 'binary\nul-byte.txt' ($utf8.GetBytes("text before a NUL") + [byte[]]@(0) + $utf8.GetBytes("text after`r`n"))
Add-Expected 'binary\nul-byte.txt' 'binary' $false 'none' $true
$rng = New-Object System.Random(20261217)
$rand = New-Object byte[] 65536
$rng.NextBytes($rand)
Write-Bytes 'binary\random-bytes.txt' $rand
Add-Expected 'binary\random-bytes.txt' 'binary' $false 'none' $true
$png = [byte[]]@(0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13, 0x49, 0x48, 0x44, 0x52) + $rand[0..1023]
Write-Bytes 'binary\image-named.c' $png
Add-Expected 'binary\image-named.c' 'binary' $false 'none' $true

# Non-Latin names.
foreach ($n in @("names\$cyr.txt", "names\$cjk.md", "names\$emoji notes.txt", "names\$cyr\$cjk\$emoji.json")) {
    Write-Text $n @('{', "  `"name`": `"$cyr $cjk $emoji`"", '}') "`n" $utf8 $false
    Add-Expected $n 'utf-8' $false 'lf' $false
}

# A read-only file: the editor must not save over it without asking.
$ro = 'misc\read-only.txt'
Write-Text $ro @('This file is read-only.') "`r`n" $utf8 $false
Set-ItemProperty -LiteralPath (Join-Path $Path $ro) -Name IsReadOnly -Value $true
Add-Expected $ro 'utf-8' $false 'crlf' $false

# A file with very long lines (one line of 1 MB).
$long = 'x' * (1024 * 1024)
Write-Text 'misc\long-line.txt' @($long, 'short line') "`n" $utf8 $false
Add-Expected 'misc\long-line.txt' 'utf-8' $false 'lf' $false

# The large file: numbered CRLF lines of 100 bytes each.
if ($LargeMB -gt 0) {
    $rel = 'large\large.log'
    $full = Join-Path $Path $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    $want = [int64]$LargeMB * 1024 * 1024
    $have = -1
    if (Test-Path -LiteralPath $full) { $have = (Get-Item -LiteralPath $full).Length }
    if ($have -ne $want) {
        $fs = New-Object IO.FileStream($full, [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::None, 1048576)
        try {
            $line = 0L
            $written = 0L
            $sb = New-Object System.Text.StringBuilder
            while ($written -lt $want) {
                [void]$sb.Clear()
                for ($i = 0; $i -lt 10000; $i++) {
                    $line++
                    [void]$sb.Append(('{0,12} INFO the quick brown fox jumps over the lazy dog; a line for the large-file mode.' -f $line).PadRight(98).Substring(0, 98))
                    [void]$sb.Append("`r`n")
                }
                $chunk = $utf8.GetBytes($sb.ToString())
                $n = [int][Math]::Min([int64]$chunk.Length, $want - $written)
                $fs.Write($chunk, 0, $n)
                $written += $n
            }
        } finally { $fs.Dispose() }
    }
    # No hash for the large file: it takes too long and the size is enough.
    Add-Expected $rel 'ascii' $false 'crlf' $false $false
}

$json = ConvertTo-Json -Depth 4 @($expected)
[IO.File]::WriteAllText((Join-Path $Path 'expected.json'), $json, $utf8)
Write-Host "Text fixture ready: $Path ($($expected.Count) files)"
