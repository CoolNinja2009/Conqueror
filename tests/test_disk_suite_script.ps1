# Tests tools/test_disk_suite.ps1 without rights and without a disk:
#   1. its last safety net (Test-Request) with a false Windows
#   2. a dry run of all cases (tests/disk_suite_false.ps1)
#   3. the sequence of the requests: each one is for a virtual disk of the run, and the disk of Windows gets only plans
#   4. each request through the real parsers of ConquerorAdmin.exe, ConquerorDisk.exe and ConquerorDiskWrite.exe. No answer may be `protocol`.
#      The helper has disks from a file (the numbers start at 900), and its engines are the stub. The reader and the writer get files.
#      Part 4 needs a build with developer tools, and a process without administrator rights.
param([Parameter(Mandatory)][string]$Script, [Parameter(Mandatory)][string]$Bin, [string]$Only = '.', [string]$Requests)
Set-StrictMode -Version 1
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$utf8 = New-Object Text.UTF8Encoding $false
$script:bad = 0
function Assert([string]$what, [bool]$ok, [string]$more = '') { if (-not $ok) { $script:bad++; "FAIL $what $more" } }
$work = Join-Path ([IO.Path]::GetFullPath($env:TEMP)) ('Conqueror-suitetest-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
[void][IO.Directory]::CreateDirectory($work)

# ---- 1. the safety net ----
$errors = $null
$tree = [Management.Automation.Language.Parser]::ParseFile($Script, [ref]$null, [ref]$errors)
if ($errors) { $errors | ForEach-Object { "$_" }; exit 1 }
& {
    foreach ($f in $tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -in 'Get-RequestDisks', 'Test-OwnNumber', 'Test-Request' }) { . ([scriptblock]::Create($f.Extent.Text)) }
    $Run = 'Z:\run'
    $script:plansOnly = $false
    $script:keptDisks = @{}
    $own = [pscustomobject]@{ Number = 7; BusType = 'File Backed Virtual'; Location = 'Z:\run\a.vhdx'; Size = 100; IsSystem = $false; IsBoot = $false }
    $real = [pscustomobject]@{ Number = 1; BusType = 'SATA'; Location = 'PCI'; Size = 500; IsSystem = $false; IsBoot = $false }
    $other = [pscustomobject]@{ Number = 8; BusType = 'File Backed Virtual'; Location = 'Z:\run2\a.vhdx'; Size = 100; IsSystem = $false; IsBoot = $false }
    $script:all = @($own, $real, $other)
    function Get-Disk { $script:all }
    $ref = { param($n, $size) [ordered]@{ number = $n; size = $size } }
    $good = & $ref 7 100
    $no = { param($what, $o) $ok = $false; try { Test-Request $o } catch { $ok = $true }; Assert "the net stops $what" $ok }
    $yes = { param($what, $o) $why = ''; try { Test-Request $o } catch { $why = "$_" }; Assert "the net permits $what" (-not $why) $why }
    & $yes 'a read of our disk' @{ req = 'read'; op = 'facts'; disk = $good }
    foreach ($q in @('a real disk', (& $ref 1 500)), @('a virtual disk of another program', (& $ref 8 100)), @('another size', (& $ref 7 200)), @('a disk that is gone', (& $ref 9 100))) {
        & $no "a read of $($q[0])" @{ req = 'read'; op = 'facts'; disk = $q[1] }
        & $no "a care of $($q[0])" @{ req = 'read'; op = 'care'; disk = $q[1]; args = @{ do = 'trim' } }
        & $no "a plan of the engine for $($q[0])" @{ req = 'plan'; op = 'format'; disk = $q[1] }
        & $no "a clone to $($q[0])" @{ req = 'plan'; op = 'clone'; disk = $good; args = @{ target = $q[1] } }
        & $no "a plan of the writer for $($q[0])" @{ req = 'read'; op = 'write_plan'; args = @{ op = 'clear'; targets = @($q[1]) } }
        & $no "a second target that is $($q[0])" @{ req = 'read'; op = 'write_plan'; args = @{ op = 'clear'; targets = @($good, $q[1]) } }
        & $no "a source that is $($q[0])" @{ req = 'read'; op = 'image_make'; args = @{ source = @{ disk = $q[1] } } }
    }
    $script:keptDisks = @{}
    & $no 'an apply without a plan' @{ req = 'apply'; plan = 1 }
    & $no 'a write without a plan' @{ req = 'read'; op = 'write_apply'; args = @{ write = 1 } }
    & $yes 'a plan' @{ req = 'read'; op = 'write_plan'; args = @{ op = 'clear'; targets = @($good) } }
    & $yes 'its apply' @{ req = 'read'; op = 'write_apply'; args = @{ write = 1 } }
    & $no 'a second apply of one plan' @{ req = 'read'; op = 'write_apply'; args = @{ write = 1 } }
    & $yes 'a plan of the engine' @{ req = 'plan'; op = 'delete'; disk = $good }
    $script:all = @($real, [pscustomobject]@{ Number = 7; BusType = 'USB'; Location = 'PCI'; Size = 100; IsSystem = $false; IsBoot = $false })
    & $no 'an apply when the number is now of a USB disk' @{ req = 'apply'; plan = 1 }
    foreach ($do in 'hibernate', 'sleep', 'power') { & $no $do @{ req = 'read'; op = 'care'; args = @{ do = $do } } }
    & $no 'a change of the start entries' @{ req = 'read'; op = 'write_plan'; args = @{ op = 'clear' }; disk = (& $ref 1 500) }
    $script:plansOnly = $true
    & $yes 'a plan for the system disk in its case' @{ req = 'plan'; op = 'delete'; disk = (& $ref 1 500) }
    foreach ($o in @{ req = 'apply'; plan = 1 }, @{ req = 'read'; op = 'write_apply' }, @{ req = 'read'; op = 'care' }, @{ req = 'read'; op = 'image_make' }, @{ req = 'read'; op = 'pool' }, @{ req = 'resume' }) { & $no "$($o.req) $($o.op) in the case of the system disk" $o }
}

# ---- 2. the dry run ----
if (-not $Requests) {
    $Requests = "$work\dry.json.requests"
    $text = & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $Script -DryRun -Bin $Bin -Out "$work\dry.json" -Only $Only
    Assert 'the dry run has no failed check' ($LASTEXITCODE -eq 0) "$text"
    if ($LASTEXITCODE) { [IO.File]::ReadAllLines("$work\dry.json.log") | Where-Object { $_ -match '\] FAIL' } }
    "$text"
}
$all = @([IO.File]::ReadAllLines($Requests) | Where-Object { $_ } | ForEach-Object { $x = ConvertFrom-Json $_; [pscustomobject]@{ case = $x.case; to = $x.to; o = (ConvertFrom-Json $x.line); fixture = $x.fixture } })
Assert 'the dry run has requests' ($all.Count -gt 20) "$($all.Count)"

# ---- 3. the sequence ----
$planned = $null
$ops = @{}
foreach ($x in $all) {
    $o = $x.o
    $a = $o.args
    $ops["$($x.to) $($o.req) $($o.op) $($a.op) $($a.do) $($a.step)"] = 1
    $refs = @($o.disk; $a.targets; $a.target | Where-Object { $_.number }; $a.source.disk) | Where-Object { $_ }
    $windows = @($refs | Where-Object { $_.number -lt 900 })
    if ($windows.Count) { Assert "only the case system names the disk of Windows, and only in a plan" ($x.case -eq 'system' -and ($o.req -eq 'plan' -or $o.op -eq 'write_plan')) (ConvertTo-Json $o -Compress -Depth 8) }
    if ($o.req -eq 'plan' -or $o.op -eq 'write_plan') { $planned = $refs }
    if ($o.req -eq 'apply' -or $o.op -eq 'write_apply') { Assert 'an apply has a plan for virtual disks before it' (@($planned).Count -and -not @($planned | Where-Object { $_.number -lt 900 }).Count) $x.case; $planned = $null }
    Assert 'no request changes the PC' ($a.do -notin 'hibernate', 'sleep', 'power' -and $a.op -notin 'start_entries', 'win_start' -and $o.op -notin 'start_entries', 'win_start')
    if ($x.to -eq 'writer') { $path = "$($o.path)$(@($o.targets)[0].path)"; Assert 'the writer gets only a virtual disk' ($path -match '^\\\\\.\\PhysicalDrive9\d\d$') $path }
}
"$($all.Count) requests, $($ops.Count) kinds"

# ---- 4. the real parsers ----
function Start-Child([string]$exe, [string]$arguments) {
    $i = New-Object Diagnostics.ProcessStartInfo $exe, $arguments
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardInput = $true; $i.RedirectStandardOutput = $true
    [Diagnostics.Process]::Start($i)
}
function Send-Line($p, [string]$line) { $b = $utf8.GetBytes($line + "`n"); $p.StandardInput.BaseStream.Write($b, 0, $b.Length); $p.StandardInput.BaseStream.Flush() }
function Read-End($p, [string]$what) {
    while ($true) {
        $r = $p.StandardOutput.ReadLineAsync()
        if (-not $r.Wait(60000) -or $null -eq $r.Result) { return [pscustomobject]@{ event = 'none'; code = 'protocol'; message = "no answer to $what" } }
        $e = ConvertFrom-Json $r.Result
        if ($e.event -notin 'progress', 'row', 'ready', 'warning') { return $e }
    }
}
$me = New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())
$ready = -not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
foreach ($f in 'ConquerorAdmin.exe', 'ConquerorDisk.exe', 'ConquerorDiskWrite.exe', 'disks_engine_stub.exe') { if (-not (Test-Path -LiteralPath "$Bin\$f")) { "without the real parsers: $f isn't in $Bin"; $ready = $false } }
if ($ready) {
    $new = @{}                                                   # operations of a build that is newer than the one in $Bin
    $box = "$work\box"
    [void][IO.Directory]::CreateDirectory($box)
    Copy-Item "$Bin\ConquerorAdmin.exe", "$Bin\ConquerorDisk.exe" $box
    foreach ($f in 'partmove.exe', 'ssdclone.exe', 'ConquerorDiskWrite.exe') { Copy-Item "$Bin\disks_engine_stub.exe" "$box\$f" }
    # the variables are for the children of this process only
    $env:CONQUEROR_DISKS_FIXTURE = "$box\disks.json"
    $env:CONQUEROR_DISKS_DIR = $box
    $env:CONQUEROR_DISKS_HASH = (Get-FileHash -LiteralPath "$Bin\disks_engine_stub.exe" -Algorithm SHA256).Hash.ToLowerInvariant()
    $h = 'f' * 64
    [IO.File]::WriteAllText("$box\write_plan.txt", "{`"event`":`"plan`",`"plan`":`"$h`",`"loses_data`":true,`"can_apply`":true,`"min`":1048576,`"parts`":[],`"steps`":[],`"checks`":[]}`n", $utf8)
    foreach ($f in 'plan.txt', 'check.txt', 'apply.txt') { [IO.File]::WriteAllText("$box\$f", "{`"event`":`"error`",`"code`":`"engine`",`"message`":`"the stub`"}`n@exit 1`n", $utf8) }
    [IO.File]::WriteAllText("$box\disks.json", '{"disks":[]}', $utf8)
    $sharedTree = [Management.Automation.Language.Parser]::ParseFile((Join-Path (Split-Path $Script) 'test_disks.ps1'), [ref]$null, [ref]$null)
    Add-Type -TypeDefinition $sharedTree.Find({ param($a) $a -is [Management.Automation.Language.StringConstantExpressionAst] -and $a.Value.Contains('class CqSession') }, $true).Value
    $s = New-Object CqSession "$box\ConquerorAdmin.exe"
    $e = ConvertFrom-Json $s.Receive(30000)
    Assert 'the real helper starts without rights' ($e.event -eq 'ready') (ConvertTo-Json $e -Compress)
    $id = 0
    $count = 0
    $good = 0
    $plans = 0
    foreach ($x in $all | Where-Object { $_.to -eq 'helper' }) {
        $o = $x.o
        $care = $o.op -eq 'care'
        $pool = $o.op -eq 'pool' -and $o.args.step -ne 'apply'  # the list and the plans only read, and the names of the disks are false
        if (-not ($o.req -eq 'plan' -or $o.op -eq 'write_plan' -or $care -or $pool)) { continue }
        # a care of the real helper would work on a drive letter of this PC, so it gets an empty list: the parser comes first, then "not there"
        $fixture = if ($care) { '{"disks":[]}' } else { ConvertTo-Json $x.fixture -Compress -Depth 10 }
        [IO.File]::WriteAllText("$box\disks.json", $fixture, $utf8)
        if ($o.op -eq 'write_plan') {
            if ($o.args.from_table) { $o.args.from_table = "$work\table.json"; [IO.File]::WriteAllText($o.args.from_table, '{"v":1,"sector":512,"size":3145728000,"areas":[]}', $utf8) }
            foreach ($d in $x.fixture.disks) {
                $seen = [ordered]@{ event = 'done'; serials = @(if ($d.serial) { $d.serial }); model = $d.model; size = $d.size; sector = $d.sector; guid = $(if ($d.style -eq 'gpt') { $d.guid } elseif ($d.style -eq 'mbr') { '00000000' }); style = $d.style; layout = $h }
                [IO.File]::WriteAllText("$box\identify-$($d.number).txt", (ConvertTo-Json $seen -Compress) + "`n", $utf8)
            }
        }
        $id++
        $o.id = $id
        $s.Send((ConvertTo-Json $o -Compress -Depth 12))
        do { $line = $s.Receive(60000); $e = if ($line) { ConvertFrom-Json $line } else { [pscustomobject]@{ event = 'none'; id = $id; code = 'protocol' } } } while ($e.id -ne $id -or $e.event -in 'progress', 'row')
        $count++
        if ($o.op -eq 'write_plan') { $plans++; if ($e.event -eq 'done') { $good++ } }
        $name = "$($o.args.op)$($o.args.do)"
        if (($e.code -eq 'protocol' -and $name -eq 'to_basic') -or ($pool -and $e.message -like 'Unknown operation*')) { $new[$(if ($pool) { 'pool' } else { $name })] = 1; continue }
        if ($pool) { "  pool $name gives $($e.event) $($e.code) $($e.message)" }
        Assert "the helper knows the request $($o.op) $name" ($e.code -ne 'protocol') "$($e.message) $(ConvertTo-Json $o -Compress -Depth 10)"
        # a request that the script wants to apply must pass the rules of the helper, and not only its parser
        if ($o.op -eq 'write_plan' -and $x.case -notin 'system', 'dynamic' -and $e.event -ne 'done') { "  $($x.case) $name gives $($e.code): $($e.message)" }
    }
    [void]$s.Close(20000)
    "the real ConquerorAdmin.exe read $count requests. $good of $plans plans of the writer are good"
    # the case "system" has about 20 plans that must be refused
    if ($Only -eq '.') { Assert 'most plans of the writer are good' ($good -gt $plans / 2) "$good of $plans" }

    # the lines of the helper to the writer, and the lines of the script to the writer
    # The numbers from 900 are of no disk on a PC, and only identify and plan go out. So each line ends after the parser, at the open of the disk.
    $lines = @(if (Test-Path "$box\writer.log") { [IO.File]::ReadAllLines("$box\writer.log") }) + @($all | Where-Object { $_.to -eq 'writer' } | ForEach-Object { ConvertTo-Json $_.o -Compress -Depth 12 })
    $lines = @($lines | Where-Object { $_ } | Sort-Object -Unique)
    $seen = @{}
    foreach ($line in $lines) {
        $o = ConvertFrom-Json $line
        # one line of each kind is enough
        $kind = ($line -replace '"(size|guid|start|length|number|from|offset|layout|plan|grow|efi)":("[^"]*"|\d+)', '"$1":0')
        if ($seen[$kind]) { continue }
        $seen[$kind] = 1
        if ($o.do -notin 'identify', 'plan' -or $line -match 'PhysicalDrive(?!9\d\d\W)') { if ($o.do -ne 'apply') { Assert 'a line to the writer is for a disk that no PC has' $false $line }; continue }
        $p = Start-Child "$Bin\ConquerorDiskWrite.exe" ''
        Send-Line $p $line
        $e = Read-End $p $line
        $p.StandardInput.Close()
        if (-not $p.WaitForExit(20000)) { $p.Kill() }
        if ($e.code -eq 'protocol' -and $o.op -eq 'to_basic') { $new.to_basic = 1; continue }
        Assert "the writer knows the request $($o.do) $($o.op)" ($e.code -ne 'protocol') "$($e.message) $line"
    }
    "the real ConquerorDiskWrite.exe read $($seen.Count) kinds of requests"

    # the reads: the reader gets a file in the place of the disk, as large as the largest one with a read
    $blank = "$work\disk.img"
    $f = [IO.File]::Create($blank); $f.SetLength(3100MB); $f.Dispose()
    [void][IO.Directory]::CreateDirectory("$work\none")
    $p = Start-Child "$Bin\ConquerorDisk.exe" 'serve --images'
    $count = 0
    $seen = @{}
    foreach ($x in $all | Where-Object { $_.to -eq 'helper' -and $_.o.req -eq 'read' }) {
        $o = $x.o
        if ($o.op -in 'write_plan', 'write_apply', 'care', 'pool', 'shadow', 'users') { continue }      # these are for the helper itself
        $file = [pscustomobject]@{ image = $blank; sector = 512 }
        if ($o.disk) { $o.disk = $file }
        if ($o.args.source.disk) { $o.args.source.disk = $file }
        if ($o.args.target.path) { $o.args.target.path = "$work\nowhere\$([IO.Path]::GetFileName($o.args.target.path))" }
        foreach ($k in 'to', 'folder') { if ($o.args.$k) { $o.args.$k = "$work\none" } }
        if ($o.op -eq 'speed') { $o.args.seconds = 1 }
        if ($o.op -eq 'scan') { Add-Member -InputObject $o.args length 1048576 -Force }
        $id++
        $o.id = $id
        $line = ConvertTo-Json $o -Compress -Depth 12
        $kind = "$($o.op) $(($o.args | ConvertTo-Json -Compress -Depth 8) -replace '\d+', '0')"
        if ($seen[$kind]) { continue }
        $seen[$kind] = 1
        Send-Line $p $line
        $e = Read-End $p $line
        $count++
        # the empty file has no partition at the place of the request, and that has other codes
        Assert "the reader knows the request $($o.op)" ($e.code -ne 'protocol') "$($e.message) $line"
    }
    $p.StandardInput.Close()
    if (-not $p.WaitForExit(20000)) { $p.Kill() }
    "the real ConquerorDisk.exe read $count requests"

    # the copy engine: only names that are nowhere, so it erases nothing
    [void][IO.Directory]::CreateDirectory("$work\jobs")
    $p = Start-Child "$Bin\ConquerorDisk.exe" "copy --jobs `"$work\jobs`""
    foreach ($x in $all | Where-Object { $_.to -eq 'copy' }) {
        $o = $x.o
        if ($o.args.paths) { $o.args.paths = @("$work\nowhere\secret.dat") }
        if ($o.args.root) { $o.args.root = "$work\nowhere\" }
        $line = ConvertTo-Json $o -Compress -Depth 8
        Send-Line $p $line
        $e = Read-End $p $line
        Assert "the copy engine knows the request $($o.op)" ($e.code -ne 'protocol') "$($e.message) $line"
    }
    $p.StandardInput.Close()
    if (-not $p.WaitForExit(20000)) { $p.Kill() }
    if ($new.Count) { "this build doesn't have: $($new.Keys -join ', '). The script gives a note there." }
}
Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
if ($script:bad) { "$script:bad failed"; exit 1 }
'the script of the disk suite is good'
