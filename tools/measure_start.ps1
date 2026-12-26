# measure_start.ps1: measures the start time of Conqueror and shows which phase is slow.
#
#   powershell -ExecutionPolicy Bypass -File tools\measure_start.ps1 -Exe <Conqueror.exe> [-Runs 10] [-Folder <folder>]
#       [-State <state folder>] [-Limit 300] [-Out <file.csv>]
#
# Each run starts the app with CONQUEROR_FRAMETIMES, waits for the window, closes the window and reads the log.
# "start" is the time from the start of the process to the second frame: the first frame is on the screen by then. "exit" is the time
# from the close of the window to the end of the process. The first run is often slower, because the files are not in memory yet.
# Without -State, the app gets a new state folder below %TEMP%, and the script removes it. With -State, give a COPY of a real state
# folder: the app writes to it. The network sheet and the panel of the first start stay off.
# The exit code is 0 when the median of the warm runs (all but the first) is at or below -Limit, 1 when it is above, 2 when a run failed.
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [ValidateRange(2, 1000)][int]$Runs = 10,
    [string]$Folder = '',
    [string]$State = '',
    [double]$Limit = 300,
    [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture
$Exe = (Resolve-Path -LiteralPath $Exe).ProviderPath
if ($Folder) { $Folder = (Resolve-Path -LiteralPath $Folder).ProviderPath.TrimEnd('\') }
if ($State) { $State = (Resolve-Path -LiteralPath $State).ProviderPath }
$work = Join-Path ([IO.Path]::GetTempPath()) ('Conqueror-start-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
[void](New-Item -ItemType Directory -Path $work)
if (-not $State) { $State = Join-Path $work 'state'; [void](New-Item -ItemType Directory -Path $State) }

function Get-Middle([double[]]$v) {
    $s = @($v | Sort-Object)
    $n = $s.Count
    if ($n % 2) { $s[($n - 1) / 2] } else { ($s[$n / 2 - 1] + $s[$n / 2]) / 2 }
}

$rows = @()
$failed = 0
try {
    for ($i = 1; $i -le $Runs; $i++) {
        $log = Join-Path $work "run$i.txt"
        $info = New-Object Diagnostics.ProcessStartInfo $Exe
        if ($Folder) { $info.Arguments = '"' + $Folder + '"' }
        $info.UseShellExecute = $false
        $info.EnvironmentVariables['CONQUEROR_FRAMETIMES'] = $log
        $info.EnvironmentVariables['CONQUEROR_STATE_DIR'] = $State
        $info.EnvironmentVariables['CONQUEROR_NO_SPARE'] = '1'        # each run starts from nothing, and leaves no process that waits
        $info.EnvironmentVariables['CONQUEROR_NET_SHEET'] = 'none'
        $info.EnvironmentVariables['CONQUEROR_PROFILE_PANEL'] = 'none'
        $p = [Diagnostics.Process]::Start($info)
        $clock = [Diagnostics.Stopwatch]::StartNew()
        while (-not $p.HasExited -and $clock.Elapsed.TotalSeconds -lt 30) {
            $p.Refresh()
            if ($p.MainWindowHandle -ne [IntPtr]::Zero) { break }
            Start-Sleep -Milliseconds 50
        }
        if ($p.HasExited -or $p.MainWindowHandle -eq [IntPtr]::Zero) {
            Write-Output ("run {0}: no window. {1}" -f $i, $(if ($p.HasExited) { "The app ended with the code $($p.ExitCode)." } else { 'The script ends the process.' }))
            if (-not $p.HasExited) { $p.Kill() }
            $failed++
            continue
        }
        Start-Sleep -Milliseconds 1500                          # the workers of the start get their time
        $memory = [Math]::Round($p.PrivateMemorySize64 / 1MB, 1)
        $clock.Restart()
        [void]$p.CloseMainWindow()                              # the app writes the log when it ends
        if (-not $p.WaitForExit(30000)) { Write-Output "run ${i}: the app did not end in 30 s."; $p.Kill(); $failed++; continue }
        $exitMs = [Math]::Round($clock.Elapsed.TotalMilliseconds)
        if ($p.ExitCode) { Write-Output "run ${i}: the app ended with the code $($p.ExitCode)."; $failed++; continue }
        $start = $null
        $marks = [ordered]@{}
        foreach ($line in [IO.File]::ReadAllLines($log)) {
            if ($line -match '^# start ([\d.]+)$') { $start = [double]::Parse($Matches[1], $inv) }
            elseif ($line -match '^# mark (.+) ([\d.]+)$') { $marks[$Matches[1]] = [double]::Parse($Matches[2], $inv) }
            elseif ($null -ne $start -and $line[0] -ne '#') { break }   # the first frame comes before the start line
        }
        if ($null -eq $start) { Write-Output "run ${i}: the log has no start time."; $failed++; continue }
        $rows += [pscustomobject]@{ run = $i; start = $start; exit = $exitMs; memory = $memory; marks = $marks }
        Write-Output ('run {0}: start {1:0} ms, exit {2} ms, memory {3} MB' -f $i, $start, $exitMs, $memory)
    }
    $warm = @($rows | Where-Object { $_.run -gt 1 })
    if (-not $warm.Count) { Write-Output 'No warm run gave a time.'; exit 2 }
    $median = Get-Middle @($warm | ForEach-Object { $_.start })
    $worst = ($warm | Measure-Object start -Maximum).Maximum
    Write-Output ''
    Write-Output 'Median time of each phase in the warm runs (ms). The phases with the most time come first:'
    $names = @($warm[0].marks.Keys)
    $phases = foreach ($n in $names) {
        $at = [array]::IndexOf($names, $n)
        $took = @($warm | Where-Object { $_.marks.Contains($n) } | ForEach-Object { $_.marks[$n] - $(if ($at) { $_.marks[$names[$at - 1]] } else { 0 }) })
        [pscustomobject]@{ phase = $n; ms = [Math]::Round((Get-Middle $took), 1) }
    }
    $phases | Sort-Object ms -Descending | Select-Object -First 10 | ForEach-Object { Write-Output ('  {0,8:0.0}  up to "{1}"' -f $_.ms, $_.phase) }
    Write-Output ''
    Write-Output ('Warm start: median {0:0} ms, longest {1:0} ms, limit {2:0} ms, failed runs {3}' -f $median, $worst, $Limit, $failed)
    if ($Out) {
        $lines = @('run,start_ms,exit_ms,memory_mb,' + (@($names | ForEach-Object { '"' + $_ + '"' }) -join ','))
        foreach ($r in $rows) {
            $lines += (@($r.run, $r.start, $r.exit, $r.memory) + @($names | ForEach-Object { $r.marks[$_] }) | ForEach-Object { [Convert]::ToString($_, $inv) }) -join ','
        }
        [IO.File]::WriteAllLines($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out), $lines)
    }
    if ($failed) { exit 2 }
    if ($median -gt $Limit) { exit 1 }
    exit 0
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
