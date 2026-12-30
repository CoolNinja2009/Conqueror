# make_quicklook_fixture.ps1: a disposable folder for testing Quick look, the metadata sheet and the image convert.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_quicklook_fixture.ps1 [-Path <folder>]
#
# Makes <Path> (default %TEMP%\Conqueror-quicklook-fixture) with one item of each kind that Quick look shows:
# pictures (PNG, JPEG, GIF, BMP), a sound file (WAV, and MP3 with ID3 tags when ffmpeg is in .deps), a font, a PDF,
# an HTML page (a preview handler), an archive, text files, a file with no preview and a folder. Running it again
# makes the folder again. Nothing outside <Path> is touched.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-quicklook-fixture')
)

$ErrorActionPreference = 'Stop'
# The script deletes -Path with all that is in it: only ever under %TEMP%.
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
$full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
if (-not [IO.Path]::GetFullPath($full).TrimEnd('\').StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "The fixture goes under %TEMP% only ($tempRoot), because the script deletes -Path. Choose a folder there."
}
if (Test-Path -LiteralPath $Path) { Remove-Item -LiteralPath $Path -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
$utf8 = New-Object System.Text.UTF8Encoding($false)

# pictures
Add-Type -AssemblyName System.Drawing
function New-Picture([string]$name, [int]$w, [int]$h, $format, [string]$label) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $rect = New-Object System.Drawing.Rectangle 0, 0, $w, $h
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush $rect, ([System.Drawing.Color]::FromArgb(255, 30, 60, 140)),
        ([System.Drawing.Color]::FromArgb(255, 240, 150, 60)), 35.0
    $g.FillRectangle($brush, $rect)
    $g.FillEllipse([System.Drawing.Brushes]::White, [int]($w * 0.62), [int]($h * 0.18), [int]($h * 0.3), [int]($h * 0.3))
    $font = New-Object System.Drawing.Font 'Segoe UI', ([float]($h / 10)), ([System.Drawing.FontStyle]::Bold)
    $g.DrawString($label, $font, [System.Drawing.Brushes]::White, [float]($w * 0.06), [float]($h * 0.7))
    $g.Dispose()
    $bmp.Save((Join-Path $Path $name), $format)
    $bmp.Dispose()
}
New-Picture 'sunset.jpg' 1600 1000 ([System.Drawing.Imaging.ImageFormat]::Jpeg) 'sunset.jpg'
New-Picture 'diagram.png' 1200 900 ([System.Drawing.Imaging.ImageFormat]::Png) 'diagram.png'
New-Picture 'banner.gif' 800 300 ([System.Drawing.Imaging.ImageFormat]::Gif) 'banner.gif'
New-Picture 'scan.bmp' 640 480 ([System.Drawing.Imaging.ImageFormat]::Bmp) 'scan.bmp'

# a sound file: three seconds of a 440 Hz tone that fades out (16-bit mono, 22050 Hz)
$rate = 22050; $seconds = 3; $n = $rate * $seconds
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter $ms
$bw.Write([Text.Encoding]::ASCII.GetBytes('RIFF')); $bw.Write([int](36 + $n * 2))
$bw.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt ')); $bw.Write([int]16); $bw.Write([int16]1); $bw.Write([int16]1)
$bw.Write([int]$rate); $bw.Write([int]($rate * 2)); $bw.Write([int16]2); $bw.Write([int16]16)
$bw.Write([Text.Encoding]::ASCII.GetBytes('data')); $bw.Write([int]($n * 2))
for ($i = 0; $i -lt $n; $i++) {
    $v = [Math]::Sin(2 * [Math]::PI * 440 * $i / $rate) * 12000 * (1 - $i / $n)
    $bw.Write([int16]$v)
}
$bw.Flush()
$wav = Join-Path $Path 'tone.wav'
[IO.File]::WriteAllBytes($wav, $ms.ToArray())
$bw.Dispose()

$ffmpeg = Get-ChildItem -Path (Join-Path $PSScriptRoot '..\.deps') -Filter ffmpeg.exe -Recurse -ErrorAction SilentlyContinue |
    Select-Object -First 1
if ($ffmpeg) {
    & $ffmpeg.FullName -hide_banner -loglevel error -y -i $wav -c:a libmp3lame -b:a 128k -id3v2_version 3 `
        -metadata title='Test tone' -metadata artist='Conqueror' -metadata album='Fixtures' -metadata date='2026' `
        -metadata track='1' (Join-Path $Path 'song.mp3')
    if ($LASTEXITCODE -ne 0) { Write-Warning 'ffmpeg could not make song.mp3' }
} else {
    Write-Warning 'No ffmpeg.exe in .deps: song.mp3 is not made'
}

# a font (a copy of a font of Windows)
Copy-Item -LiteralPath (Join-Path $env:WINDIR 'Fonts\segoeui.ttf') -Destination (Join-Path $Path 'Segoe UI.ttf')

# a PDF of one page, written by hand (the offsets of the cross-reference table are counted)
$objs = @(
    '<< /Type /Catalog /Pages 2 0 R >>',
    '<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
    '<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>',
    $null,
    '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>'
)
$text = "BT /F1 28 Tf 72 700 Td (Quick look fixture) Tj ET`nBT /F1 14 Tf 72 660 Td (A PDF of one page, for the preview handler.) Tj ET`n"
$objs[3] = "<< /Length $($text.Length) >>`nstream`n$text" + "endstream"
$sb = New-Object System.Text.StringBuilder
[void]$sb.Append("%PDF-1.4`n")
$offsets = @()
for ($i = 0; $i -lt $objs.Count; $i++) {
    $offsets += $sb.Length
    [void]$sb.Append("$($i + 1) 0 obj`n$($objs[$i])`nendobj`n")
}
$xref = $sb.Length
[void]$sb.Append("xref`n0 $($objs.Count + 1)`n0000000000 65535 f `n")
foreach ($o in $offsets) { [void]$sb.Append(('{0:D10} 00000 n ' -f $o) + "`n") }
[void]$sb.Append("trailer`n<< /Size $($objs.Count + 1) /Root 1 0 R >>`nstartxref`n$xref`n%%EOF`n")
[IO.File]::WriteAllText((Join-Path $Path 'paper.pdf'), $sb.ToString(), [Text.Encoding]::ASCII)

# an HTML page (Windows previews it with its HTML preview handler)
[IO.File]::WriteAllText((Join-Path $Path 'page.html'),
    "<!doctype html><html><body style='font-family:Segoe UI;padding:24px'><h1>Quick look fixture</h1>" +
    "<p>An HTML page for the preview handler.</p><ul><li>one</li><li>two</li></ul></body></html>", $utf8)

# text
$lines = 1..400 | ForEach-Object { "line $_`tof notes.txt: the quick brown fox jumps over the lazy dog" }
[IO.File]::WriteAllText((Join-Path $Path 'notes.txt'), ($lines -join "`r`n"), $utf8)
[IO.File]::WriteAllText((Join-Path $Path 'main.c'), "#include <stdio.h>`n`nint main(void) {`n`tprintf(""hello\n"");`n`treturn 0;`n}`n", $utf8)
[IO.File]::WriteAllText((Join-Path $Path 'README'), "A file with no extension that is text.`nQuick look reads it as text.`n", $utf8)

# an archive
$zip = Join-Path $Path 'pack.zip'
Compress-Archive -LiteralPath (Join-Path $Path 'notes.txt'), (Join-Path $Path 'main.c'), (Join-Path $Path 'diagram.png') -DestinationPath $zip

# a file with no preview, and a folder
$b = New-Object byte[] 2048
(New-Object Random 3).NextBytes($b); $b[0] = 0
[IO.File]::WriteAllBytes((Join-Path $Path 'blob.bin'), $b)
New-Item -ItemType Directory -Force -Path (Join-Path $Path 'subfolder') | Out-Null
[IO.File]::WriteAllText((Join-Path $Path 'subfolder\inside.txt'), "inside`n", $utf8)

Write-Host "Quick look fixture: $Path"
