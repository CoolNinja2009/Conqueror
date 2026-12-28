# Run the real picker in a disposable folder beside the build. Keep the last capture for inspection.
param([Parameter(Mandatory)][string]$Exe)
$ErrorActionPreference = 'Stop'
$exePath = (Resolve-Path -LiteralPath $Exe).Path
$root = Join-Path (Split-Path -Parent $exePath) ('picker-test-' + [guid]::NewGuid())
$dir = Join-Path $root 'file samples'
$empty = Join-Path $dir 'nested\empty'
[IO.Directory]::CreateDirectory($empty) | Out-Null
$one = Join-Path $dir 'outline.txt'
$two = Join-Path $dir 'report.txt'
[IO.File]::WriteAllText($one, 'first')
[IO.File]::WriteAllText($two, 'unchanged')

function Test-PickerCase([string]$Request, [string]$Keys, [int]$Code, [string[]]$Paths = @()) {
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $exePath
    $info.Arguments = "--picker $Request --dir ""$dir"""
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    $info.EnvironmentVariables['CONQUEROR_STATE_DIR'] = Join-Path $root 'state'
    $info.EnvironmentVariables['CONQUEROR_APPEARANCE'] = 'normal-light'
    $info.EnvironmentVariables['BARE_EVENTS'] = $Keys
    $info.EnvironmentVariables['BARE_CAPTURE'] = Join-Path $root 'last.bmp'
    $info.EnvironmentVariables['BARE_CAPTURE_FRAMES'] = '110'
    $proc = [Diagnostics.Process]::Start($info)
    try {
        if (!$proc.WaitForExit(15000)) { throw "Timeout for $Request" }
        $actual = $proc.StandardOutput.ReadToEnd().TrimEnd()
        if ($proc.ExitCode -ne $Code -or $actual -cne ($Paths -join [char]10)) {
            throw "Failed $Request ($Keys). Exit $($proc.ExitCode), output '$actual'. Fixture $root"
        }
        "Passed $Request ($Keys)"
    } finally { $proc.Dispose() }
}

Test-PickerCase 'open' '25:key:alt+n;32:text:report.txt;45:key:enter' 0 $two
Test-PickerCase 'multi' '24:key:end;36:key:shift+up;50:key:enter' 0 @($one,$two)
Test-PickerCase 'folder' '25:key:enter' 0 $dir
Test-PickerCase 'folder' '18:key:home;25:key:enter;45:key:home;55:key:enter;75:key:enter' 0 $empty
# New folder, then Enter for the name and Enter for the folder, faster than the list shows the new folder
Test-PickerCase 'folder' '25:key:ctrl+shift+n;35:text:Fresh;45:key:enter;47:key:enter' 0 (Join-Path $dir 'Fresh')
Test-PickerCase 'save --name Notes.txt' '25:key:ctrl+shift+n;35:text:Deep;45:key:enter;47:key:enter;85:key:alt+n;92:key:enter' 0 (Join-Path $dir 'Deep\Notes.txt')
Test-PickerCase 'folder' '25:key:ctrl+shift+n;35:text:Slow;45:key:enter;90:key:enter' 0 (Join-Path $dir 'Slow')
Test-PickerCase 'open --name missing.txt' '20:key:alt+n;35:key:enter;70:key:esc' 1
Test-PickerCase 'save --name Notes --filter *.txt' '30:key:enter' 0 (Join-Path $dir 'Notes.txt')
Test-PickerCase 'save --name report.txt' '25:key:enter;48:key:esc;60:key:esc' 1
Test-PickerCase 'save --name report.txt' '25:key:enter;48:key:enter' 0 $two
Test-PickerCase 'save --name CON.txt' '30:key:enter;65:key:esc' 1
Test-PickerCase 'save --name missing\file.txt' '30:key:enter;65:key:esc' 1
Test-PickerCase 'save --name "two words" --ext pdf' '30:key:enter' 0 (Join-Path $dir 'two words.pdf')
Test-PickerCase 'open' '30:key:esc' 1
Test-PickerCase 'unknown' '' 2
if ([IO.File]::ReadAllText($two) -cne 'unchanged' -or [IO.Directory]::GetFiles($dir).Length -ne 2) {
    throw "Picker modified the fixture at $root"
}
