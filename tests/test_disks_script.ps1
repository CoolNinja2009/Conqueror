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
function Get-Disk { param($Number) if ($script:diskError) { throw 'no answer' }; $script:disks | Where-Object { $null -eq $Number -or $_.Number -eq $Number } }
function Get-Partition {
    [CmdletBinding()] param($DiskNumber, $DriveLetter)
    if ($script:partError) { throw 'access denied' }
    $r = @($script:parts | Where-Object { if ($DriveLetter) { $_.DriveLetter -eq $DriveLetter } else { $_.DiskNumber -eq $DiskNumber } })
    if (-not $r.Count) { $PSCmdlet.ThrowTerminatingError((New-Object Management.Automation.ErrorRecord (New-Object Exception 'none'), 'CmdletizationQuery_NotFound_DiskNumber', 'ObjectNotFound', $null)) }
    $r
}
function Get-Volume { param($Partition, $ErrorAction) [pscustomobject]@{ FileSystem = $Partition.fs; FileSystemLabel = 'x'; DriveLetter = $Partition.DriveLetter } }
function Get-ChildItem { param($LiteralPath, [switch]$Force, $ErrorAction) $script:items }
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
}
Reset-World
$t = New-RealFake
Add-FakePart $t.disk $MiB 'Q'
Test-Throw 'another list of partitions is refused' '*has the partitions*' { Confirm-RealDisk $t '' $false }
Confirm-RealDisk $t '1048576:10485760' $false
$script:items = @([pscustomobject]@{ Name = 'letter.txt' })
Test-Throw 'a partition with files is refused' '*holds files*' { Confirm-RealDisk $t '1048576:10485760' $false }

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

"$script:count checks, $script:failed failed"
exit $(if ($script:failed) { 1 } else { 0 })
