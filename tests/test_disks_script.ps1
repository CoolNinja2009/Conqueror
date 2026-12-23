# Tests the safety rules of tools/test_disks.ps1 without rights and without a disk: it takes only the functions of the script (never its
# main part) and gives them a false Windows. No line here asks for a disk of this PC.
param([Parameter(Mandatory)][string]$Script)
Set-StrictMode -Version 1
$ErrorActionPreference = 'Stop'
$errors = $null
$tree = [Management.Automation.Language.Parser]::ParseFile($Script, [ref]$null, [ref]$errors)
if ($errors) { $errors | ForEach-Object { "$_" }; exit 1 }
foreach ($f in $tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] }) { . ([scriptblock]::Create($f.Extent.Text)) }
Add-Type -TypeDefinition 'public static class CqDisk { public static System.Collections.Hashtable All = new System.Collections.Hashtable();
    public static string[] Names(int n) { return (string[])All[n]; } }'

# ---- the false Windows ----
$MiB = [uint64]1048576
$Run = 'Z:\run'
$Minutes = 1
$journal = 'Z:\none'
$script:id = 0
$script:lost = $null
$script:caseName = 'test'
function Write-Line([string]$s) { }
function Start-Sleep { }
function Update-Disk { param($Number, $ErrorAction) }      # without it, PowerShell loads the real functions over the false ones
function Get-Disk { param($Number) if ($script:diskError) { throw 'no answer' }; $script:disks | Where-Object { $null -eq $Number -or $_.Number -eq $Number } }
function Get-Partition {
    [CmdletBinding()] param($DiskNumber, $DriveLetter)
    if ($script:partError) { throw 'access denied' }
    $r = @($script:parts | Where-Object { if ($DriveLetter) { $_.DriveLetter -eq $DriveLetter } else { $_.DiskNumber -eq $DiskNumber } })
    if (-not $r.Count) { $PSCmdlet.ThrowTerminatingError((New-Object Management.Automation.ErrorRecord (New-Object Exception 'none'), 'CmdletizationQuery_NotFound_DiskNumber', 'ObjectNotFound', $null)) }
    $r
}
function Get-Volume { param($Partition, $ErrorAction) [pscustomobject]@{ FileSystem = $Partition.fs; FileSystemLabel = 'x'; DriveLetter = $Partition.DriveLetter } }
function Get-ChildItem { param($LiteralPath, [switch]$Force, [switch]$Recurse, [switch]$File, $ErrorAction) if ($Recurse) { $script:inside } else { $script:items } }
function Set-Attached($t, [bool]$on) { $t.disk.Number = $t.number; $script:disks = @($script:disks | Where-Object { $_ -ne $t.disk }) + @(if ($on) { $t.disk }) }
function New-Files([string]$root, [int]$mb) { [void]$script:wrote.Add($root); @{ a = 1 } }
function Test-Files { }
function Send-Request($o) { [void]$script:sent.Add($o) }
function Receive-Event { & $script:answer $script:sent[$script:sent.Count - 1] }

$script:failed = 0
$script:count = 0
function Confirm-That([string]$what, [bool]$ok) { $script:count++; if (-not $ok) { $script:failed++; "FAIL $what" } }
function Test-Throw([string]$what, [string]$like, [scriptblock]$code) {
    $m = ''
    try { [void](& $code) } catch { $m = "$_" }
    Confirm-That "$what ($m)" ($m -like $like)
}
function New-FakeDisk([int]$number, [string]$file, [string]$style = 'GPT', [string]$bus = 'File Backed Virtual') {
    [CqDisk]::All[$number] = [string[]]@("S$number", 'Fake')
    [pscustomobject]@{ Number = $number; BusType = $bus; Location = $file; Size = 100 * $MiB; IsSystem = $false; IsBoot = $false; PartitionStyle = $style; Guid = '{g}'
        NumberOfPartitions = 0; Path = "\\?\disk$number"; UniqueId = "U$number"; IsOffline = $false; IsReadOnly = $false }
}
function Add-FakePart($d, [uint64]$at, [string]$letter, [string]$fs = 'NTFS') {
    $d.NumberOfPartitions++
    $script:parts += [pscustomobject]@{ DiskNumber = $d.Number; Offset = $at; Size = 10 * $MiB; PartitionNumber = $d.NumberOfPartitions; Guid = "{p$at}"; Type = 'Basic'; DriveLetter = $letter; fs = $fs }
}
function Reset-World {
    $script:disks = @(); $script:parts = @(); $script:items = @(); $script:lost = $null; $script:diskError = $false; $script:partError = $false
    $script:sent = New-Object Collections.ArrayList
    $script:wrote = New-Object Collections.ArrayList
    $script:results = New-Object Collections.ArrayList
    $script:answer = { param($o) if ($o.req -eq 'plan') { [pscustomobject]@{ event = 'plan'; plan = $o.id; can_apply = $true; min = 1; max = 1e12; id = $o.id } } else { [pscustomobject]@{ event = 'done'; seconds = 1 } } }
}
function New-VhdFake([int]$number, [string]$name) {
    $d = New-FakeDisk $number "$Run\$name.vhdx"
    $script:disks += $d
    @{ kind = 'vhd'; file = $d.Location; size = $d.Size; disk = $d; number = $number }
}
function New-RealFake([string]$style = 'GPT') {
    $d = New-FakeDisk 5 'usb' $style 'USB'
    $script:disks += $d
    @{ kind = 'real'; serial = 'S5'; model = 'Fake'; size = $d.Size; disk = $d }
}

# ---- the target ----
Reset-World
$t = New-VhdFake 7 'a'
Confirm-That 'a disk of this run is accepted' ((Get-Target $t).Number -eq 7)
$t.disk.IsSystem = $true
Test-Throw 'a system disk is refused' '*disk of the system*' { Get-Target $t }
Test-Throw 'a file of another folder is refused' "*isn't of this run*" { Get-Target @{ kind = 'vhd'; file = 'Z:\other\a.vhdx'; size = 1 } }

# ---- a failed question is not "empty" (F) ----
Reset-World
$t = New-VhdFake 7 'a'
Confirm-That 'a disk without partitions has none' (@(Get-Parts $t).Count -eq 0)
$t.disk.NumberOfPartitions = 1
Test-Throw 'a missing partition is an error' '*has 1*' { Get-Parts $t }
$script:partError = $true
Test-Throw 'a failed question is an error' '*access denied*' { Get-Parts $t }

Reset-World
$t = New-RealFake 'RAW'
Test-Throw 'a disk without a table is refused' '*-AllowRaw*' { Confirm-RealDisk $t '' $false }
Reset-World
$t = New-RealFake 'RAW'
Confirm-RealDisk $t '' $true
Confirm-That 'a disk without a table is accepted with -AllowRaw' ($t.path -eq '\\?\disk5')
foreach ($fs in 'RAW', '') {
    Reset-World
    $t = New-RealFake
    Add-FakePart $t.disk $MiB 'Q' $fs
    Test-Throw "a partition with the file system '$fs' is refused" '*no readable volume*' { Confirm-RealDisk $t '1048576:10485760' $true }
    Test-Throw 'also with another list' '*has the partitions*' { Confirm-RealDisk $t '0:10485760' $true '' -1 $true }
    Confirm-RealDisk $t '1048576:10485760' $false '' -1 $true
}
Reset-World
$t = New-RealFake
Add-FakePart $t.disk $MiB 'Q'
Test-Throw 'another list of partitions is refused' '*has the partitions*' { Confirm-RealDisk $t '' $false }
Confirm-RealDisk $t '1048576:10485760' $false
$script:items = @([pscustomobject]@{ Name = 'letter.txt' })
Test-Throw 'a partition with files is refused' '*holds files*' { Confirm-RealDisk $t '1048576:10485760' $false }
# a disk with files is erased only with the exact list of its root folder and the number of its files
$script:items = @([pscustomobject]@{ Name = 'letter.txt'; PSIsContainer = $false }, [pscustomobject]@{ Name = '[BOOT]'; PSIsContainer = $true; FullName = 'Q:\[BOOT]' },
    [pscustomobject]@{ Name = 'System Volume Information'; PSIsContainer = $true; FullName = 'Q:\System Volume Information' })
$script:inside = @([pscustomobject]@{ Name = 'a' }, [pscustomobject]@{ Name = 'b' })
foreach ($bad in @('letter.txt', 3), @('letter.txt|[BOOT]|more', 3), @('letter.txt|[boot]', 3), @('letter.txt|[BOOT]', 2), @('letter.txt|[BOOT]', -1)) {
    Test-Throw "the list '$($bad[0])' with $($bad[1]) files is refused" '*other files than the list*' { Confirm-RealDisk $t '1048576:10485760' $false $bad[0] $bad[1] }
}
Test-Throw 'the number of files alone is refused' '*holds files*' { Confirm-RealDisk $t '1048576:10485760' $false '' 3 }
Confirm-RealDisk $t '1048576:10485760' $false '[BOOT]|letter.txt' 3
Add-FakePart $t.disk (20 * $MiB) 'R'
Test-Throw 'a disk with two partitions and files is refused' '*holds files*' { Confirm-RealDisk $t '1048576:10485760,20971520:10485760' $false '[BOOT]|letter.txt' 3 }

# ---- one failed check of a real disk ends the run (G) ----
foreach ($change in 'gone', 'path', 'unique') {
    Reset-World
    $t = New-RealFake
    Confirm-RealDisk $t '' $false
    $keep = $script:disks
    switch ($change) { 'gone' { $script:disks = @() } 'path' { $t.disk.Path = 'other' } 'unique' { $t.disk.UniqueId = 'other' } }
    Test-Throw "$change stops the case" '*' { Get-Target $t }
    $script:disks = $keep
    $t.disk.Path = $t.path; $t.disk.UniqueId = $t.unique
    Test-Throw "$change stops also the cases after it" '*run on the real disk stops*' { Get-Target $t }
    $script:ran = $false
    Invoke-Case 'later' { $script:ran = $true }
    Confirm-That "$change starts no other case" (-not $script:ran -and $script:results[0].ok -eq $false)
}
Reset-World
$t = New-RealFake
Confirm-RealDisk $t '' $false
$script:answer = { param($o) if ($o.req -eq 'plan') { [pscustomobject]@{ event = 'plan'; plan = 1; can_apply = $true } } else { [pscustomobject]@{ event = 'error'; code = 'identity' } } }
Test-Throw 'an identity error of the helper stops the run' '*run on the real disk stops*' { Invoke-Op $t 'setup' $null $null }
Confirm-That 'the stop stays' ([bool]$script:lost)

# ---- the root of a partition (H) ----
Reset-World
$t = New-VhdFake 7 'a'
Add-FakePart $t.disk $MiB 'Q'
$part = $script:parts[0]
Confirm-That 'the root is the letter of the partition' ((Get-Root $t $part) -eq 'Q:\')
$t.disk.Number = 8                                               # the disk got another number, and another disk has the old one
$script:disks += New-FakeDisk 7 'user'
$script:disks[1].NumberOfPartitions = 1
[CqDisk]::All[8] = [string[]]@('S8', 'Fake')
Test-Throw 'an old disk number gives no root' '*' { Get-Root $t $part }
Reset-World
$t = New-VhdFake 7 'a'
Add-FakePart $t.disk $MiB ''
Test-Throw 'a partition without a letter gives no root' '*has no letter*' { Get-Root $t $script:parts[0] }

# ---- a failed letter writes nothing (B) ----
Reset-World
$t = New-VhdFake 7 'a'
Add-FakePart $t.disk $MiB 'Q'
Add-FakePart $t.disk (11 * $MiB) ''
$script:parts[1].Size = 300 * $MiB
$script:parts[1].fs = 'exFAT'
$script:answer = { param($o)
    $script:op = if ($o.req -eq 'plan') { $o.op } else { $script:op }
    if ($o.req -eq 'plan') { [pscustomobject]@{ event = 'plan'; plan = 1; can_apply = $true; min = 1; max = 1e12 } }
    elseif ($script:op -eq 'letter') { [pscustomobject]@{ event = 'error'; code = 'denied' } } else { [pscustomobject]@{ event = 'done'; seconds = 1 } } }
function Get-Data($t) { @(Get-Parts $t | Select-Object -First $script:show) }
$script:show = 1
$plan = @{ test = 1 }
function Get-FreeLetter { 'R' }
# the second partition is there from the moment of its creation
function New-Plan([string]$op, $diskRef, $partRef, $values, [switch]$Once) { if ($op -eq 'create' -and $values.fs -eq 'exFAT') { $script:show = 2 }; $o = @{ req = 'plan'; id = 1; op = $op }; Send-Request $o; Receive-Event 1 1 }
$script:show = 1
Test-Style $t 'gpt'
$letters = @($script:sent | Where-Object { $_.op -eq 'letter' }).Count
Confirm-That "a failed letter ends the case ($letters)" ($letters -eq 1)
Confirm-That 'no file goes to a letter that is not ours' (@($script:wrote | Where-Object { $_ -ne 'Q:\' }).Count -eq 0 -and $script:wrote.Count -eq 1)
foreach ($name in 'Get-Data', 'New-Plan', 'Get-FreeLetter') { . ([scriptblock]::Create(($tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -eq $name }).Extent.Text)) }

# ---- the swap sends an apply only when the number is the same (A) ----
foreach ($same in $true, $false) {
    foreach ($busy in $false, $true) {
        Reset-World
        $list = @((New-VhdFake 7 'blank'), (New-VhdFake $(if ($same) { 7 } else { 8 }) 'data'), (New-VhdFake $(if ($same) { 7 } else { 9 }) 'other'))
        foreach ($x in $list) { $x.disk.PartitionStyle = if ($x.file -like '*blank*') { 'RAW' } else { 'GPT' } }
        function Get-Data($t) { [pscustomobject]@{ PartitionNumber = 1; Offset = $MiB; Size = $MiB; Guid = '{p}'; DriveLetter = 'Q'; DiskNumber = 7 } }
        function Get-Root($t, $part) { 'Q:\' }
        function Test-Op { $true }
        $script:first = $busy
        $script:answer = { param($o)
            if ($o.req -eq 'plan') { return [pscustomobject]@{ event = 'plan'; plan = 1; can_apply = $true } }
            if ($script:first) { $script:first = $false; return [pscustomobject]@{ event = 'error'; code = 'busy' } }
            [pscustomobject]@{ event = 'error'; code = 'identity' } }
        Test-Swap $list
        $applies = @($script:sent | Where-Object { $_.req -eq 'apply' }).Count
        Confirm-That "swap, same number $same, busy ${busy}: $applies applies" ($applies -eq $(if (-not $same) { 0 } elseif ($busy) { 6 } else { 5 }))
        if (-not $same) { Confirm-That 'each skipped case has a note' (@($script:results | Where-Object { $_.detail -like '*sent no apply*' }).Count -eq 5) }
    }
}
Reset-World                                                      # the number changes during the busy retry
$list = @((New-VhdFake 7 'blank'), (New-VhdFake 7 'data'), (New-VhdFake 7 'other'))
foreach ($x in $list) { $x.disk.PartitionStyle = if ($x.file -like '*blank*') { 'RAW' } else { 'GPT' } }
$script:first = $true
$script:answer = { param($o)
    if ($o.req -eq 'plan') { return [pscustomobject]@{ event = 'plan'; plan = 1; can_apply = $true } }
    if ($script:first) { $script:first = $false; [CqDisk]::All[8] = [string[]]@('S', 'Fake'); $list[1].number = 8; return [pscustomobject]@{ event = 'error'; code = 'busy' } }
    [pscustomobject]@{ event = 'error'; code = 'identity' } }
Test-Swap $list
Confirm-That 'a new number in the busy retry sends no second apply' (@($script:sent | Where-Object { $_.req -eq 'apply' }).Count -eq 1)

function Restore-Function([string[]]$names) {
    foreach ($f in $tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $names -contains $_.Name }) { . ([scriptblock]::Create(($f.Extent.Text -replace '^function ', 'function script:'))) }
}
Restore-Function 'Get-Data', 'Get-Root', 'Test-Op'

# ---- the read of the surface ----
Add-ScanType
function Invoke-Scan([long]$size, [int]$most, $bad, [int]$code = 23) {
    $script:asked = 0
    [CqScan]::Run($size, $most, [Func[long, int, int]] { param($at, $n)
        if ($at % 4096 -or $at + $n -gt $size) { throw "a read at $at with $n bytes" }
        $script:asked++
        foreach ($b in $bad) { if ($at -lt $b[1] -and $at + $n -gt $b[0]) { return $code } }
        0 }, $null)
}
$size = [long](9 * $MiB + 8192)
$r = Invoke-Scan $size 9 @()
Confirm-That 'a good disk is read to its end, in large blocks' ($r.Complete -and -not $r.Bad.Count -and $r.Done -eq $size -and $script:asked -eq 3)
$r = Invoke-Scan $size 9 @(@(5000000, 5000001), @(4193792, 4194816), @($size, $size))
Confirm-That 'bad areas have their places' ($r.Complete -and (($r.Bad | ForEach-Object { $_ -join '-' }) -join ' ') -eq '4190208-4198400 4997120-5001216')
$r = Invoke-Scan $size 9 @(, @(($size - 1), $size))
Confirm-That 'the last bytes count' ($r.Complete -and $r.Bad.Count -eq 1 -and $r.Bad[0][1] -eq $size)
$r = Invoke-Scan $size 2 @(@(0, 1), @(100000, 100001), @(200000, 200001))
Confirm-That 'too many bad areas end the read' (-not $r.Complete -and $r.Why -like '*more than 2*' -and $r.Done -eq 0)
$r = Invoke-Scan $size 9 @(, @(5000000, 5000001)) 1167
Confirm-That 'a disk that went away is not a good disk' (-not $r.Complete -and $r.Why -like '*went away*' -and -not $r.Bad.Count)

function Open-Reader($number) {
    $script:opened = $number
    $o = [pscustomobject]@{ Reader = [Func[long, int, int]] { param($at, $n) if ($at -eq $script:badAt) { 23 } else { 0 } } }
    $o | Add-Member -MemberType ScriptMethod -Name Dispose -Value { }
    $o
}
foreach ($q in @(-1, 'clean'), @(($MiB * 8), '*1 bad areas*')) {
    Reset-World
    $t = New-RealFake
    Confirm-RealDisk $t '' $false
    $caught = $null
    $w = New-Work $t 1
    Confirm-That 'no allocate before the read of the surface' ($null -eq $w -and -not $script:sent.Count)
    $script:badAt = $q[0]
    Test-Surface $t
    Confirm-That "the surface is $($q[1])" ($t.surface -like $q[1] -and $script:opened -eq 5 -and -not $script:sent.Count)
    if ($q[0] -ge 0) {
        Test-Allocate $t 1 1
        Test-Broken $t 'kill' 1
        Confirm-That 'a disk with a bad area gets no allocate' (-not $script:sent.Count)
        Confirm-That 'the report has its place' (@($script:results | Where-Object { $_.check -eq 'bad area' -and $_.detail -like "from byte $($MiB * 8) *" }).Count -eq 1)
    } else {
        Test-Throw 'a clean disk gets the job' 'sent' { $script:answer = { throw 'sent' }; New-Work $t 1 }
    }
}
Reset-World
$t = New-RealFake
Confirm-RealDisk $t '' $false
$script:disks = @()
Test-Throw 'a disk that is gone has no surface' '*' { Test-Surface $t }
Confirm-That 'and stays without an allocate' ($t.surface -ne 'clean')

# ---- the journal of the user ----
$Run = Join-Path ([IO.Path]::GetTempPath()) ('cq-script-' + [guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory $Run)
Remove-Item function:Get-ChildItem
try {
    $journal = "$Run\partmove.journal"
    Confirm-That 'no journal' ((Read-Journal) -eq '' -and -not (Test-UserJournal))
    [IO.File]::WriteAllText($journal, "kind=alloc`ndisk=5`ndisk_guid=AAAA`nend`n")
    Confirm-That 'a journal of another disk is of the user' (Test-UserJournal)
    [IO.File]::WriteAllText("$Run\kill.guid", 'aaaa')
    Confirm-That 'a journal of a case is not' (-not (Test-UserJournal) -and (Test-OurJournal @{ guid = 'aaaa' }) -and -not (Test-OurJournal @{ guid = 'bbbb' }))
} finally { [IO.Directory]::Delete($Run, $true) }

# ---- only the engine of this session can die ----
$Bin = 'Z:\bin'
$script:s = [pscustomobject]@{ HelperId = 40 }
$now = Get-Date
function Get-CimInstance { param($Class, $Filter) $script:processes }
function Open-Process([int]$id) { $script:opened = $id; $script:process }
function New-FakeProcess([int]$parent, [string]$path) { [pscustomobject]@{ ProcessId = 41; ParentProcessId = $parent; ExecutablePath = $path; CreationDate = $now } }
$script:process = [pscustomobject]@{ MainModule = [pscustomobject]@{ FileName = 'Z:\bin\partmove.exe' }; StartTime = $now }
$good = New-FakeProcess 40 '\\?\Z:\bin\partmove.exe'
foreach ($q in @('ours', @(, $good), $true), @('another parent', @(, (New-FakeProcess 39 'Z:\bin\partmove.exe')), $false), @('another folder', @(, (New-FakeProcess 40 'C:\x\partmove.exe')), $false),
               @('another program', @(, (New-FakeProcess 40 'Z:\bin\ssdclone.exe')), $false), @('two', @($good, $good), $false), @('none', @(), $false)) {
    $script:processes = $q[1]
    $script:opened = 0
    Confirm-That "the engine: $($q[0])" ([bool](Get-Engine) -eq $q[2] -and ($script:opened -eq 41) -eq $q[2])
}
$script:processes = @(, $good)
$script:process.StartTime = $now.AddSeconds(9)
Confirm-That 'a new process with the same number is not the engine' ($null -eq (Get-Engine))
$script:process.StartTime = $now
$script:process.MainModule.FileName = 'C:\x\partmove.exe'
Confirm-That 'also not one with another file' ($null -eq (Get-Engine))

# ---- the rounds and their end ----
foreach ($name in 'plan', 'rounds') {
    $q = $tree.Find({ param($n) $n -is [Management.Automation.Language.AssignmentStatementAst] -and $n.Left.Extent.Text -eq "`$$name" }.GetNewClosure(), $false)
    . ([scriptblock]::Create($q.Extent.Text))
}
$all = @($rounds | ForEach-Object { $_ })
Confirm-That 'each case is in one round' (((@($plan.Keys) | Sort-Object) -join ' ') -eq (($all | Sort-Object) -join ' ') -and $rounds.Count -eq 3)
foreach ($round in $rounds) {
    $sizes = @(foreach ($c in $round) { if ($c -ne 'swap') { for ($i = 0; $i -lt $plan[$c].Count; $i++) { (New-VhdTarget $c $i).size } } else { (New-VhdTarget $c 0).size } })
    Confirm-That "no two blank disks of a round have one size: $($round -join ' ')" (@($sizes | Select-Object -Unique).Count -eq $sizes.Count)
}
Confirm-That 'the disks of swap have one size' (@(0..2 | ForEach-Object { (New-VhdTarget 'swap' $_).size } | Select-Object -Unique).Count -eq 1)

# ---- Windows prepares a disk after a failed setup: only a virtual one ----
$Run = 'Z:\run'
$script:win = New-Object Collections.ArrayList
function Clear-Disk { param($Path, [switch]$RemoveData, [switch]$RemoveOEM, [switch]$Confirm, $ErrorAction) [void]$script:win.Add("clear $Path"); $script:disks[0].PartitionStyle = 'RAW' }
function Initialize-Disk { param($Path, $PartitionStyle, $ErrorAction) [void]$script:win.Add("init $Path $PartitionStyle"); $script:disks[0].PartitionStyle = $PartitionStyle }
function Remove-Partition { param($InputObject, [switch]$Confirm, $ErrorAction) [void]$script:win.Add('remove') }
function New-Partition { param($DiskPath, $Offset, $Size, [switch]$AssignDriveLetter, $ErrorAction) [void]$script:win.Add("new $DiskPath $($Offset / $MiB) $($Size / $MiB)"); [pscustomobject]@{ fs = 'x'; DriveLetter = 'Q'; PartitionNumber = 1 } }
function Format-Volume { param($Path, $FileSystem, $NewFileSystemLabel, [switch]$Force, [switch]$Confirm, $ErrorAction) [void]$script:win.Add("format $FileSystem $NewFileSystemLabel") }
function Get-Vol { [pscustomobject]@{ Path = 'v' } }
Reset-World
Confirm-That 'a real disk gets nothing from Windows' (-not (Set-LayoutByWindows @{ kind = 'real' } 'gpt' @(, @('A', 0))) -and -not $script:win.Count)
$script:disks = @(New-FakeDisk 7 'Z:\run\w.vhdx' 'GPT')
$t = @{ kind = 'vhd'; file = 'Z:\run\w.vhdx'; size = 100 * $MiB }
Confirm-That 'a virtual disk gets its partitions' (Set-LayoutByWindows $t 'gpt' @(@('A', 20), @('B', 30, 'exFAT')))
Confirm-That "in the correct order: $($script:win -join ',')" (($script:win -join ',') -eq 'clear \\?\disk7,init \\?\disk7 GPT,new \\?\disk7 1 20,format NTFS A,new \\?\disk7 21 30,format exFAT B')
$script:win.Clear()
$script:disks[0].Location = 'Z:\other\w.vhdx'
Test-Throw 'a disk of another file gets nothing from Windows' '*' { Set-LayoutByWindows $t 'gpt' @(, @('A', 0)) }
Confirm-That 'and no command' (-not $script:win.Count)

Reset-World
$script:detached = New-Object Collections.ArrayList
function Set-Attached($t, [bool]$on) { [void]$script:detached.Add($t.file); if ($t.file -eq 'Z:\run\b') { throw 'diskpart failed' } }
$script:disks = @('a', 'b', 'd' | ForEach-Object { [pscustomobject]@{ Number = 1; Location = "Z:\run\$_" } })
Remove-Attached @('a', 'b', 'c', 'd' | ForEach-Object { @{ file = "Z:\run\$_" } })
Confirm-That 'a disk that is away already gets no detach, and an error stops no other one' (($script:detached -join ' ') -eq 'Z:\run\a Z:\run\b Z:\run\d')

# ---- a break in the middle of a copy ----
function New-Work { @{ size = 1 } }
function Get-Engine { $o = [pscustomobject]@{ x = 1 }; $o | Add-Member -MemberType ScriptMethod -Name Kill -Value { [void]$script:did.Add("kill at $($script:at)"); $script:dead = $true }; if ($script:hasEngine) { $o } }
function Set-Attached($t, [bool]$on) { [void]$script:did.Add("attached $on at $($script:at)"); if (-not $on) { $script:dead = $true } }
function Start-Allocate($w, $during) {
    $script:dead = $false
    foreach ($e in @([pscustomobject]@{ phase = 'examine'; done = 5 }, [pscustomobject]@{ phase = 'copy'; done = 0 }) + @(1..9 | ForEach-Object { [pscustomobject]@{ phase = 'copy'; done = $_ } })) {
        $script:at = "$($e.phase) $($e.done)"
        & $during $e
        if ($script:dead) { return [pscustomobject]@{ event = 'error'; code = 'engine' } }
    }
    [pscustomobject]@{ event = 'done' }
}
function Read-Journal { "inner=copy:1:1`n" }
function Test-OurJournal { $true }
function Resume-Work { [void]$script:did.Add('resume'); [pscustomobject]@{ event = 'done' } }
function Test-Allocated { $true }
function Test-Work { }
function Test-Volumes { }
foreach ($q in @('kill', $true, '^kill at copy [1-5],resume$'), @('kill', $false, '^$'), @('detach', $true, '^attached False at copy [1-5],attached True at copy [1-5],resume$')) {
    Reset-World
    $script:did = New-Object Collections.ArrayList
    $script:hasEngine = $q[1]
    Test-Broken @{ kind = 'vhd' } $q[0] 1
    $did = $script:did -join ','
    Confirm-That "$($q[0]), engine $($q[1]): $did" ($did -match $q[2])
}
Test-Throw 'only a virtual disk gets other clusters' '*Only a virtual disk*' { Set-Cluster @{ kind = 'real' } $null 65536 }

"$script:count checks, $script:failed failed"
exit $(if ($script:failed) { 1 } else { 0 })
