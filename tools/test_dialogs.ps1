# Tests the Open and Save dialogs of other apps with a real app (Windows Forms in PowerShell), the registration, the dialog
# DLL and the real picker. docs/notes/file-dialogs.md has the results.
#   tools\test_dialogs.ps1 -Bin build\bin\Release [-X86] [-Capture folder -Frames 40]
# It registers the DLL for this user for the time of the test and undoes it at the end. The files are in a new folder under
# %TEMP%, and Conqueror uses a state folder there. BARE_EVENTS gives the picker its keys.
param([Parameter(Mandatory)][string]$Bin, [switch]$X86, [string]$Capture, [int]$Frames = 200, [int]$AtOnce = 3, [string]$Only = '.')
$ErrorActionPreference = 'Stop'
$Bin = (Resolve-Path $Bin).Path
$root = Join-Path $env:TEMP ("Conqueror-dialogs-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$dir = New-Item -ItemType Directory "$root\files\sub" -Force | ForEach-Object { $_.Parent.FullName }
Set-Content "$dir\one.txt" 'unchanged' -NoNewline
Set-Content "$dir\two.txt" 'unchanged' -NoNewline
Set-Content "$dir\pic.png" 'x' -NoNewline
$shell = if ($X86) { "$env:WINDIR\SysWOW64\WindowsPowerShell\v1.0\powershell.exe" } else { "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" }
$shots = if ($Capture) { (New-Item -ItemType Directory -Force $Capture).FullName } else { $root }
$cases = New-Object Collections.ArrayList
function Test-Dialog($name, $events, $code, $expect) { if ($name -match $Only) { [void]$cases.Add(@{ name = $name; events = $events; code = $code; expect = $expect.Trim() }) } }
function Start-Case($c) {
    $script = "Add-Type -AssemblyName System.Windows.Forms, PresentationFramework; [Windows.Forms.Application]::EnableVisualStyles(); `$dir = '$dir'; $($c.code)"
    $script = "`$ProgressPreference = 'SilentlyContinue'; " + $script
    $info = New-Object Diagnostics.ProcessStartInfo
    $info.FileName = $shell
    $info.Arguments = "-NoProfile -Sta -EncodedCommand " + [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($script))
    if ($c.code -match '^host (\S+)$') { $info.FileName = "$Bin\dialog_host.exe"; $info.Arguments = "$($Matches[1]) `"$dir`"" }
    $info.UseShellExecute = $false; $info.RedirectStandardOutput = $true; $info.CreateNoWindow = $true
    $set = @{ CONQUEROR_STATE_DIR = "$root\state-$($c.name)"; CONQUEROR_NET_DIR = "$root\net"; CONQUEROR_NET_SHEET = 'none'
              CONQUEROR_DIALOG_TRACE = "$root\$($c.name).txt"; BARE_EVENTS = $c.events
              BARE_CAPTURE = "$shots\$($c.name).bmp"; BARE_CAPTURE_FRAMES = "$Frames" }   # the frame limit keeps the picker drawing
    foreach ($k in $set.Keys) { $info.EnvironmentVariables[$k] = $set[$k] }
    $c.watch = [Diagnostics.Stopwatch]::StartNew()
    $c.p = [Diagnostics.Process]::Start($info)
}
function Stop-Case($c) {
    if (-not $c.p.WaitForExit(15000)) { $c.p.Kill(); $got = 'time-out' } else { $got = $c.p.StandardOutput.ReadToEnd().Trim() }
    $trace = if (Test-Path "$root\$($c.name).txt") { Get-Content "$root\$($c.name).txt" -Raw } else { '' }
    $ready = if ($trace -match 'picker ready after (\d+) ms') { "ready $($Matches[1]) ms" } else { 'no picker' }
    $ok = ($Capture -and (Test-Path "$shots\$($c.name).bmp")) -or ($got -eq $c.expect -and $trace -match 'picker ready')
    if (-not $ok) { $script:failed++ }
    '{0} {1} ({2}){3}' -f $(if ($ok) { 'ok  ' } else { 'FAIL' }), $c.name, $ready, $(if ($ok) { '' } else { ": got [$got], not [$($c.expect)]" })
}
$failed = 0
$open = '$d = New-Object Windows.Forms.OpenFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text|*.txt|All|*.*"; '
$save = '$d = New-Object Windows.Forms.SaveFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text|*.txt|Log|*.log"; $d.DefaultExt = "txt"; '
$end = '$r = $d.ShowDialog(); "$r " + ($d.FileNames -join ";")'
Test-Dialog 'open-typed' '30:key:alt+n; 34:text:two.txt; 40:key:enter' ($open + $end) "OK $dir\two.txt"
Test-Dialog 'open-cancel' '30:key:esc' ($open + $end) 'Cancel '
Test-Dialog 'open-many' '30:key:alt+n; 34:text:"one.txt" "two.txt"; 40:key:enter' ($open + '$d.Multiselect = $true; ' + $end) "OK $dir\one.txt;$dir\two.txt"
Test-Dialog 'open-missing' '30:key:alt+n; 34:text:nothing.txt; 40:key:enter; 70:key:esc' ($open + $end) 'Cancel '
Test-Dialog 'save-new' '30:text:note; 40:key:enter' ($save + $end) "OK $dir\note.txt"
Test-Dialog 'save-replace' '40:key:enter; 60:key:enter' ($save + '$d.FileName = "one.txt"; ' + $end) "OK $dir\one.txt"
Test-Dialog 'save-keep' '40:key:enter; 60:key:esc; 70:key:esc' ($save + '$d.FileName = "one.txt"; ' + $end) 'Cancel one.txt'
Test-Dialog 'app-refuses' '40:key:enter; 80:key:esc' ($save + '$d.FileName = "new"; $script:n = 0; $d.add_FileOk({ param($s, $e) $script:n++; $e.Cancel = $true }); $r = $d.ShowDialog(); "$r $script:n"') 'Cancel 1'
Test-Dialog 'wpf-open' '40:key:alt+n; 44:text:two.txt; 50:key:enter' '$d = New-Object Microsoft.Win32.OpenFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text|*.txt|All|*.*"; $r = $d.ShowDialog(); "$r " + $d.FileName' "True $dir\two.txt"
Test-Dialog 'wpf-save' '40:text:draft; 50:key:enter' '$d = New-Object Microsoft.Win32.SaveFileDialog; $d.InitialDirectory = $dir; $d.Filter = "Text|*.txt"; $d.DefaultExt = ".txt"; $r = $d.ShowDialog(); "$r " + $d.FileName' "True $dir\draft.txt"
if (-not $X86) {
    Test-Dialog 'folder-current' '40:key:enter' 'host folder' "OK $dir"
    Test-Dialog 'folder-typed' '40:key:alt+n; 44:text:sub; 50:key:enter' 'host folder' "OK $dir\sub"
    Test-Dialog 'controls' '50:key:enter' 'host controls' "OK $dir\report.html 11 22 1 me"
    Test-Dialog 'flags' '40:key:alt+n; 44:text:later.txt; 50:key:enter' 'host flags' "OK $dir\later.txt"
    Test-Dialog 'legacy' '40:key:alt+n; 44:text:two.txt; 50:key:enter' 'host legacy' "OK $dir\two.txt"
    Test-Dialog 'legacy-save' '40:text:old; 50:key:enter' 'host legacy-save' "OK $dir\old.txt"
}
$p = Start-Process "$Bin\ConquerorOpen.exe" '--set-dialogs' -Wait -PassThru
if ($p.ExitCode) { throw "The registration failed ($($p.ExitCode))" }
try {
    for ($i = 0; $i -lt $cases.Count; $i += $AtOnce) {
        $group = $cases[$i..([Math]::Min($i + $AtOnce, $cases.Count) - 1)]
        foreach ($c in $group) { Start-Case $c }
        foreach ($c in $group) { Stop-Case $c }
    }
} finally {
    $p = Start-Process "$Bin\ConquerorOpen.exe" '--undo-dialogs' -Wait -PassThru
    if ($p.ExitCode) { Write-Warning "The undo failed ($($p.ExitCode))" }
}
if ((Get-Content "$dir\one.txt" -Raw) -cne 'unchanged' -or (Get-ChildItem $dir -File).Count -ne 3) { $failed++; 'FAIL the picker changed a file' }
"traces: $root"
if ($failed) { exit 1 }
