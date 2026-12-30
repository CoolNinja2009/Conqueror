# a11y_keys.ps1: the keyboard-only pass of milestone 5 (docs/notes/m5-a11y-keyboard-pass.md).
#
#   powershell -ExecutionPolicy Bypass -File tools\a11y_keys.ps1 [-Exe <Conqueror.exe>] [-Out <folder>] [-Keep]
#
# Makes a small fixture with tools\make_fixture.ps1 in <Out> (default %TEMP%\Conqueror-a11y-keys). For each
# appearance (Normal, Liquid) and each contrast preset (off, aquatic, desert), it starts Conqueror once for each
# case with a new state folder, scripted keys (BARE_EVENTS) and one capture (BARE_CAPTURE). It converts the
# captures to PNG and makes one sheet for each run (<Out>\sheet-<run>.png). Nothing outside <Out> changes.
# The script removes <Out> at the end, unless -Keep is given.
param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\build-claude\bin\Release\Conqueror.exe'),
    [string]$Out = (Join-Path $env:TEMP 'Conqueror-a11y-keys'),
    [switch]$Keep
)
$ErrorActionPreference = 'Stop'
$Exe = (Resolve-Path $Exe).Path
# The script deletes <Out> with all that is in it, before and after the run: only ever under %TEMP%.
$tempRoot = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
$Out = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)).TrimEnd('\')
if (-not $Out.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase)) { throw "-Out must be a folder below $tempRoot, because the script deletes it." }
if (Test-Path -LiteralPath $Out) { Remove-Item -LiteralPath $Out -Recurse -Force }
$fx = Join-Path $Out 'fixture'
& powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'make_fixture.ps1') -Count 20 -Path $fx | Out-Null

# Each case: the keys by frame, and the frame of the capture. "open" cases stop before Esc, so the capture
# shows what opened; the next case presses Esc and shows that it closed.
$cases = [ordered]@{
    '01-tab'          = @('30:key:tab; 38:key:tab; 46:key:tab; 54:key:shift+tab', 80)
    '02-list'         = @('30:key:down; 36:key:down; 42:key:end; 48:key:home; 54:key:shift+down', 80)
    '03-navigate'     = @('30:key:home; 36:key:enter; 56:key:alt+left; 76:key:alt+right; 96:key:alt+up; 116:key:backspace', 150)
    '04a-palette'     = @('30:key:ctrl+k; 44:text:new; 52:key:down', 80)
    '04b-palette-esc' = @('30:key:ctrl+k; 44:text:new; 52:key:down; 60:key:esc', 90)
    '05a-rename'      = @('30:key:home; 36:key:f2; 50:text:zzz', 80)
    '05b-rename-esc'  = @('30:key:home; 36:key:f2; 50:text:zzz; 58:key:esc', 90)
    '06a-new-folder'  = @('30:key:ctrl+shift+n', 70)
    '06b-new-esc'     = @('30:key:ctrl+shift+n; 50:key:esc', 80)
    '07-settings'     = @('30:key:ctrl+comma; 50:key:tab; 58:key:tab; 66:key:ctrl+tab', 100)
    '08a-more'        = @('30:key:shift+tab; 46:key:enter; 60:key:down', 90)
    '08b-more-esc'    = @('30:key:shift+tab; 46:key:enter; 60:key:down; 68:key:esc', 100)
}
$runs = @('normal light|off', 'normal light|aquatic', 'normal light|desert', 'liquid dark|off', 'liquid dark|aquatic', 'liquid dark|desert')

$saved = @{}
foreach ($v in 'CONQUEROR_STATE_DIR', 'CONQUEROR_APPEARANCE', 'BARE_CONTRAST', 'BARE_EVENTS', 'BARE_CAPTURE', 'BARE_CAPTURE_FRAMES') {
    $saved[$v] = [Environment]::GetEnvironmentVariable($v)
}
try {
    foreach ($run in $runs) {
        $look, $contrast = $run -split '\|'
        $tag = ($look -split ' ')[0] + "-$contrast"
        $dir = Join-Path $Out $tag
        New-Item -ItemType Directory $dir | Out-Null
        $n = 0
        foreach ($name in $cases.Keys) {
            $n++
            $state = Join-Path $dir "state-$name"
            New-Item -ItemType Directory $state | Out-Null
            $env:CONQUEROR_STATE_DIR = $state
            $env:CONQUEROR_APPEARANCE = $look
            $env:BARE_CONTRAST = $contrast
            $env:BARE_EVENTS = $cases[$name][0]
            $env:BARE_CAPTURE = Join-Path $dir "$name.bmp"
            $env:BARE_CAPTURE_FRAMES = $cases[$name][1]
            $p = Start-Process $Exe -ArgumentList "`"$fx`"" -PassThru
            if (-not $p.WaitForExit(60000)) { $p.Kill(); Write-Warning "$tag $name did not end" }
            & ffmpeg -loglevel error -y -i (Join-Path $dir "$name.bmp") (Join-Path $dir ('c{0:D2}.png' -f $n))
            Remove-Item (Join-Path $dir "$name.bmp")
        }
        & ffmpeg -loglevel error -y -i (Join-Path $dir 'c%02d.png') -vf 'scale=640:-1,tile=4x3' -frames:v 1 (Join-Path $Out "sheet-$tag.png")
        "$tag done"
    }
    # The fixture must be as before: F2 and Ctrl+Shift+N always ended with Esc.
    $names = (Get-ChildItem $fx).Name
    if ($names -match 'zzz') { Write-Warning 'case 5: a name changed' } else { 'case 5: no name changed' }
    if ($names -match '^New folder') { Write-Warning 'case 6: a folder was made' } else { 'case 6: no folder was made' }
} finally {
    foreach ($v in $saved.Keys) { [Environment]::SetEnvironmentVariable($v, $saved[$v]) }
    if (-not $Keep) { Remove-Item -Recurse -Force $Out -ErrorAction SilentlyContinue }
}
