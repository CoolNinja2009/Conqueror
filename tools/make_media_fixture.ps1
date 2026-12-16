# make_media_fixture.ps1: a disposable folder of videos for trying Conqueror's media features.
#
#   powershell -ExecutionPolicy Bypass -File tools\make_media_fixture.ps1 [-Path <folder>] [-Ffmpeg <ffmpeg.exe>]
#
# Makes <Path> (default %TEMP%\Conqueror-media-fixture) with testsrc + sine test videos of 5 s, 61 s and
# 5 min 30 s in mp4, mkv and webm, a Cyrillic and an emoji name, a 0-byte .mp4, random bytes named .mkv,
# and a video in a 10-level nested folder. It writes expected.json with each file's relative name and
# duration in seconds (null when the file is not a playable video). Nothing outside <Path> is touched.
# Running it twice in the same folder works.
param(
    [string]$Path = (Join-Path $env:TEMP 'Conqueror-media-fixture'),
    [string]$Ffmpeg = ''
)

$ErrorActionPreference = 'Stop'

if (-not $Ffmpeg) {
    $cmd = Get-Command ffmpeg.exe -ErrorAction SilentlyContinue
    if (-not $cmd) {
        throw 'ffmpeg is needed to make the media fixture. Pass -Ffmpeg <path to ffmpeg.exe> or put ffmpeg on PATH.'
    }
    $Ffmpeg = $cmd.Source
}
if (-not (Test-Path -LiteralPath $Ffmpeg -PathType Leaf)) {
    throw "ffmpeg was not found at: $Ffmpeg"
}
$Ffmpeg = (Resolve-Path -LiteralPath $Ffmpeg).Path

New-Item -ItemType Directory -Force -Path $Path | Out-Null
$Path = (Resolve-Path -LiteralPath $Path).Path
$expected = New-Object System.Collections.ArrayList

function Add-Expected([string]$name, $duration) {
    [void]$expected.Add([ordered]@{ name = $name; duration = $duration })
}

function Make-Video([string]$rel, [int]$seconds) {
    $out = Join-Path $Path $rel
    $dir = Split-Path -Parent $out
    if ($dir) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    $ext = [IO.Path]::GetExtension($rel).ToLowerInvariant()
    if ($ext -eq '.webm') {
        $codec = @('-c:v', 'libvpx', '-deadline', 'realtime', '-cpu-used', '8', '-b:v', '100k',
                   '-c:a', 'libvorbis', '-b:a', '32k')
    } else {
        $codec = @('-c:v', 'libx264', '-preset', 'ultrafast', '-pix_fmt', 'yuv420p',
                   '-c:a', 'aac', '-b:a', '32k')
    }
    $ff = @('-hide_banner', '-loglevel', 'error', '-y',
            '-f', 'lavfi', '-i', 'testsrc=size=160x90:rate=10',
            '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=44100') + $codec +
          @('-t', "$seconds", '-shortest', $out)
    & $Ffmpeg @ff
    if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed making $rel (exit $LASTEXITCODE)" }
    Add-Expected $rel $seconds
}

$durations = 5, 61, 330
$formats = 'mp4', 'mkv', 'webm'
foreach ($d in $durations) {
    foreach ($f in $formats) {
        $name = 'testsrc {0}s.{1}' -f $d, $f
        Make-Video $name $d
    }
}

# Non-Latin names from code points, so this file stays ASCII (Windows PowerShell 5.1 reads it as ANSI).
$cyr = -join ([char[]](0x041A, 0x043B, 0x0438, 0x043F))   # Cyrillic
$emoji = [char]::ConvertFromUtf32(0x1F3AC)                 # clapper board
Make-Video "$cyr 5s.mp4" 5
Make-Video "$emoji clip 5s.mkv" 5

# A video ten folders down.
$deep = 'nested'
for ($level = 1; $level -le 10; $level++) { $deep = Join-Path $deep ('d{0:d2}' -f $level) }
Make-Video (Join-Path $deep 'deep.mp4') 5

# Two files that are not playable videos.
$empty = Join-Path $Path 'empty.mp4'
[IO.File]::WriteAllBytes($empty, [byte[]]@())
Add-Expected 'empty.mp4' $null

$random = Join-Path $Path 'random.mkv'
$bytes = New-Object byte[] 50000
$rng = [Security.Cryptography.RandomNumberGenerator]::Create()
try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
[IO.File]::WriteAllBytes($random, $bytes)
Add-Expected 'random.mkv' $null

$json = Join-Path $Path 'expected.json'
$text = ConvertTo-Json -InputObject @($expected) -Depth 4
[IO.File]::WriteAllText($json, $text + "`r`n", (New-Object System.Text.UTF8Encoding($false)))
"Made $($expected.Count) media fixture files in $Path"
