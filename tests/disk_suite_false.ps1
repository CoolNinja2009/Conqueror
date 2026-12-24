# The false Windows and the false programs of `tools/test_disk_suite.ps1 -DryRun`. A disk is an object, a volume is a folder of the run, and an
# answer is what the real program gives when all goes well. No function here asks for a disk of this PC. Each request goes into the file
# `requests` of the run with the disks at that moment, and tests/test_disk_suite_script.ps1 gives it to the real parsers.
Add-Type -TypeDefinition 'public static class CqDisk { public static string[] Names(int n) { return n == 2 ? new[] { "SERIAL-2", "Disk of Windows" } : new[] { "", "Msft Virtual Disk" }; } }'

$script:dryDisks = New-Object Collections.ArrayList
$script:dryNext = 900
$script:dryQueue = New-Object Collections.Queue
$script:dryPlan = $null
$script:dryWrite = $null
$script:dryBit = 'off'
$script:drySecret = ''
$script:dryPools = @()
function New-DryPart([uint64]$offset, [uint64]$size, [string]$fs, [string]$label, [string]$type = 'Basic') {
    $dir = "$Run\vol-$([guid]::NewGuid().ToString('N'))\"
    [void][IO.Directory]::CreateDirectory($dir)
    [pscustomobject]@{ PartitionNumber = 0; Offset = $offset; Size = $size; Guid = "{$([guid]::NewGuid())}"; Type = $type; DriveLetter = $null; DiskNumber = -1; IsHidden = $false; IsActive = $false; fs = $fs; label = $label; cluster = 4096; dir = $dir }
}
function New-DryObject([int]$number, [string]$file, [uint64]$size, [string]$bus, [bool]$system, [int]$sector) {
    [pscustomobject]@{ Number = $number; Location = $file; Size = $size; BusType = $bus; PartitionStyle = 'RAW'; Guid = $null; IsSystem = $system; IsBoot = $system; IsOffline = $false; IsReadOnly = $false; Path = "disk$number"
        LogicalSectorSize = $sector; NumberOfPartitions = 0; UniqueId = "u$number"; there = $true; parts = (New-Object Collections.ArrayList) }
}
function Set-DryParts($d, $parts) {
    $d.parts.Clear()
    $n = 0
    foreach ($p in @($parts | Sort-Object Offset)) { $n++; $p.PartitionNumber = $n; $p.DiskNumber = $d.Number; [void]$d.parts.Add($p) }
    $d.NumberOfPartitions = $n
}
function Set-DryStyle($d, [string]$style) { $d.PartitionStyle = $style; $d.Guid = if ($style -eq 'GPT') { "{$([guid]::NewGuid())}" } else { $null } }
$windows = New-DryObject 2 'Integrated' 500107862016 'NVMe' $true 512
Set-DryStyle $windows 'GPT'
$c = New-DryPart 1048576 104857600 'FAT32' '' 'System'
$m = New-DryPart 105906176 400000000000 'NTFS' 'Windows'
$m.DriveLetter = $env:SystemDrive[0]
Set-DryParts $windows @($c, $m)
[void]$script:dryDisks.Add($windows)

# ---- Windows ----
function Get-Disk { param($Number, $ErrorAction) $script:dryDisks | Where-Object { $_.there -and ($null -eq $Number -or $_.Number -eq $Number) } }
function Set-Disk { param($Path, $IsOffline, $ErrorAction) foreach ($d in $script:dryDisks) { if ($d.Path -eq $Path) { $d.IsOffline = $IsOffline } } }
function Update-Disk { param($Number, $Path, $ErrorAction) }
function Get-Partition {
    [CmdletBinding()] param($DiskNumber, $DriveLetter)
    $r = @($script:dryDisks | Where-Object { $_.there } | ForEach-Object { $_.parts } | Where-Object { if ($DriveLetter) { "$($_.DriveLetter)" -eq "$DriveLetter" } else { $_.DiskNumber -eq $DiskNumber } })
    if (-not $r.Count) { $PSCmdlet.ThrowTerminatingError((New-Object Management.Automation.ErrorRecord (New-Object Exception 'none'), 'CmdletizationQuery_NotFound_DiskNumber', 'ObjectNotFound', $null)) }
    $r
}
function Get-Volume { param($Partition, $ErrorAction) [pscustomobject]@{ Path = $Partition.dir; FileSystem = $Partition.fs; FileSystemLabel = $Partition.label; DriveLetter = $Partition.DriveLetter; AllocationUnitSize = $Partition.cluster; Size = $Partition.Size } }
function Repair-Volume { param($Path, [switch]$Scan, $ErrorAction) 'NoErrorsFound' }
function Write-VolumeCache { param($Path, $ErrorAction) }
function Start-Sleep { param($Seconds, $Milliseconds) }
function New-DryDisk($t) {
    [IO.File]::WriteAllBytes($t.file, (New-Object byte[] 4096))
    if ($t.how -eq 'f') { $f = [IO.File]::OpenWrite($t.file); $f.SetLength($t.size + 512); $f.Dispose() }
    $d = New-DryObject $script:dryNext $t.file $t.size 'File Backed Virtual' $false $(if ($t.how -eq 'k') { 4096 } else { 512 })
    $script:dryNext++
    $d.there = $false
    [void]$script:dryDisks.Add($d)
}
$script:drySeen = @{}                                            # the files at the last detach: the recovery finds them
function Set-DryAttached($t, [bool]$on) { foreach ($d in $script:dryDisks) { if ($d.Location -eq $t.file) { if ($d.there -eq $on) { throw 'The disk is in this state already.' }; $d.there = $on; if (-not $on) { foreach ($p in $d.parts) { foreach ($f in [IO.Directory]::GetFiles($p.dir, 'f*.bin', 'AllDirectories')) { $script:drySeen[$f] = [IO.File]::ReadAllBytes($f) } } } } } }

# ---- the requests ----
function Get-DryFixture {
    @{ disks = @(foreach ($d in $script:dryDisks | Where-Object { $_.there }) {
        $n = [CqDisk]::Names($d.Number)
        [ordered]@{ number = $d.Number; size = $d.Size; sector = $d.LogicalSectorSize; serial = $n[0]; model = $n[1]; guid = $(if ($d.Guid) { $d.Guid.Trim('{}') } else { '' }); style = $(switch ($d.PartitionStyle) { 'GPT' { 'gpt' } 'MBR' { 'mbr' } default { 'blank' } })
            bus = 'virtual'; system = $d.IsSystem; read_only = $d.IsReadOnly; offline = $d.IsOffline
            parts = @(foreach ($p in $d.parts) { [ordered]@{ number = $p.PartitionNumber; start = $p.Offset; length = $p.Size; guid = $p.Guid.Trim('{}'); type = 'ebd0a0a2-b9e5-4433-87c0-68b6b72699c7'; label = $p.label; fs = $p.fs
                mount = $(if ($p.DriveLetter) { "$($p.DriveLetter):\" } else { '' }); system = $d.IsSystem; locked = $false } }) }
    }) }
}
function Save-DryRequest([string]$to, [string]$line) {
    $o = [ordered]@{ case = $script:caseName; to = $to; line = $line; fixture = (Get-DryFixture) }
    [IO.File]::AppendAllText("$Run\requests", (ConvertTo-Json $o -Compress -Depth 10) + "`n", $utf8)
}
function Open-Session {
    $script:s = New-Object psobject -Property @{ HelperId = 0 }
    Add-Member -InputObject $script:s ScriptMethod Send { param($line) foreach ($e in @(Get-DryAnswers (ConvertFrom-Json $line))) { $script:dryQueue.Enqueue((ConvertTo-Json $e -Compress -Depth 12)) } }
    Add-Member -InputObject $script:s ScriptMethod Receive { param($ms) if ($script:dryQueue.Count) { $script:dryQueue.Dequeue() } else { throw 'The false helper has no answer.' } }
    Add-Member -InputObject $script:s ScriptMethod Close { param($ms) $true }
    [pscustomobject]@{ event = 'ready'; v = 1; engine = 'false'; ops = @('move', 'clone') }
}
function Get-DryDisk($ref) { @($script:dryDisks | Where-Object { $_.there -and $_.Number -eq $ref.number })[0] }
function Get-DryPart($d, $ref) { @($d.parts | Where-Object { $_.Offset -eq $ref.start })[0] }
function New-DryError([string]$code) { @{ event = 'error'; code = $code; message = "false $code" } }
function Copy-DryPart($p, [uint64]$offset, [uint64]$size) {
    $q = New-DryPart $offset $size $p.fs $p.label $p.Type
    foreach ($f in [IO.Directory]::GetFiles($p.dir, '*', 'AllDirectories')) { $to = $q.dir + $f.Substring($p.dir.Length); [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to)); [IO.File]::Copy($f, $to) }
    $q
}
# A check that the real helper makes before a plan: the disk of the request is the disk that is there.
function Test-DryRef($ref) {
    $d = Get-DryDisk $ref
    if (-not $d) { return $false }
    $r = Get-DiskRef $d
    $r.size -eq $ref.size -and $r.serial -eq $ref.serial -and $r.model -eq $ref.model -and $ref.style -in $r.style, 'other' -and "$($r.guid)" -eq "$($ref.guid)"
}
function Get-DryAnswers($o) {
    $e = if ($o.req -eq 'read') { Get-DryRead $o } elseif ($o.req -eq 'read_stop') { @{ event = 'stopped' } } elseif ($o.req -eq 'plan') { Get-DryPlan $o } elseif ($o.req -eq 'apply') { Invoke-DryPlan $o } else { New-DryError 'protocol' }
    foreach ($x in @($e)) { if ($x -is [Collections.IDictionary]) { $x.id = $o.id } else { Add-Member -InputObject $x id $o.id -Force }; $x }
}

# ---- partmove, ssdclone and the changes of the helper ----
function Get-DryPlan($o) {
    if (-not (Test-DryRef $o.disk)) { return New-DryError 'identity' }
    $d = Get-DryDisk $o.disk
    if ($d.IsSystem) { return New-DryError 'check' }
    if ($o.part -and -not (Get-DryPart $d $o.part)) { return New-DryError 'identity' }
    if ($o.op -ne 'setup' -and -not $d.Guid) { return New-DryError 'identity' }       # a virtual disk has no serial number
    $script:dryPlan = $o
    @{ event = 'plan'; plan = 1; op = $o.op; can_apply = $true; checks = @() }
}
function Invoke-DryPlan($unused) {
    $o = $script:dryPlan
    $script:dryPlan = $null
    $d = Get-DryDisk $o.disk
    $a = $o.args
    $p = if ($o.part) { Get-DryPart $d $o.part }
    $all = @($d.parts)
    $others = @($all | Where-Object { $_ -ne $p })
    $letter = { param($q, $w) if ($w -eq 'auto') { $q.DriveLetter = @('Y', 'X', 'W', 'V', 'U' | Where-Object { $l = $_; -not @($script:dryDisks | ForEach-Object { $_.parts } | Where-Object { $_.DriveLetter -eq $l }).Count })[0] } }
    switch ($o.op) {
        'setup' { Set-DryStyle $d $a.style.ToUpperInvariant(); $q = New-DryPart 1048576 ($d.Size - 2097152) $a.fs $a.label; Set-DryParts $d @(, $q) }
        'delete' { Set-DryParts $d $others }
        'create' { $q = New-DryPart $a.offset $a.size $a.fs $a.label; & $letter $q $a.letter; foreach ($x in $all) { if ($a.offset -lt $x.Offset + $x.Size -and $x.Offset -lt $a.offset + $a.size) { return New-DryError 'check' } }
            if ($a.offset + $a.size -gt $d.Size - 1048576) { return New-DryError 'check' }; Set-DryParts $d ($all + $q) }
        'move' { foreach ($x in $others) { if ($a.offset -lt $x.Offset + $x.Size -and $x.Offset -lt $a.offset + $p.Size) { return New-DryError 'check' } }; $p.Offset = $a.offset; Set-DryParts $d $all }
        'split' { $p.Size = 524288000; $q = New-DryPart ($p.Offset + $p.Size) 314572800 'NTFS' $a.label; foreach ($n in $a.folders) { [IO.Directory]::Move("$($p.dir)$n", "$($q.dir)$n") }; Set-DryParts $d ($all + $q) }
        'merge' { $q = @($all | Where-Object { $_.Offset -eq $a.from_start -and $_.PartitionNumber -eq $a.from })[0]; if (-not $q) { return New-DryError 'identity' }
            foreach ($n in [IO.Directory]::GetDirectories($q.dir)) { [IO.Directory]::Move($n, "$($p.dir)$([IO.Path]::GetFileName($n))") }; $p.Size += $q.Size; Set-DryParts $d @($all | Where-Object { $_ -ne $q }) }
        'cluster' { $p.cluster = $a.size }
        'convert_fs' { $p.fs = $a.fs.ToUpperInvariant() }
        'convert' { Set-DryStyle $d $a.style.ToUpperInvariant() }
        'repair' { }
        default { return New-DryError 'protocol' }
    }
    @{ event = 'done'; seconds = 1 }
}

# ---- the disk writer ----
function Get-DryWritePlan($a) {
    $script:dryWrite = $null
    foreach ($r in @($a.targets)) {
        if (-not (Test-DryRef $r)) { return New-DryError 'identity' }
        $d = Get-DryDisk $r
        if ($d.IsSystem) { return New-DryError 'check' }
        if ($d.IsReadOnly) { return New-DryError 'check' }
        if ($a.source.disk -and $a.source.disk.number -eq $r.number) { return New-DryError 'check' }
        if (-not $d.Guid) { return New-DryError 'identity' }
        if ($a.op -eq 'to_basic' -and $a.undo -notlike '*dynamic2*') { return New-DryPlanAnswer $false 'basic' }
        $sum = 0; foreach ($p in @($a.parts | Where-Object { $_ })) { $sum += [double]$p.size + [double]$p.length }
        if ($sum -gt $d.Size) { return New-DryPlanAnswer $false 'space' }
        if ($a.op -like 'clone*' -and -not $a.parts -and $d.LogicalSectorSize -ne (Get-DryDisk $a.source.disk).LogicalSectorSize) { return New-DryPlanAnswer $false 'sector' }
    }
    $script:dryWrite = $a
    New-DryPlanAnswer $true ''
}
function New-DryPlanAnswer([bool]$can, [string]$check) { @{ event = 'done'; write = 1; can_apply = $can; battery = -1; plan = @{ event = 'plan'; plan = 'x'; can_apply = $can; checks = @(if ($check) { @{ id = $check; status = 'fail'; detail = '' } }) } } }
$script:dryImage = $null
function Invoke-DryWrite($a, $targets) {
    $list = @()
    foreach ($d in $targets) {
        $all = @($d.parts)
        $p = if ($a.number) { @($all | Where-Object { $_.Offset -eq $a.start -and $_.PartitionNumber -eq $a.number })[0] }
        if ($a.number -and -not $p) { return New-DryError 'identity' }
        $more = @{}
        switch -Regex ($a.op) {
            '^(clone|restore)$' {
                $from = if ($a.source.disk) { $s = Get-DryDisk $a.source.disk; @{ style = $s.PartitionStyle; parts = @($s.parts) } } else { $script:dryImage }
                $new = if ($a.parts) { @(foreach ($q in $a.parts) { $p = @($from.parts | Where-Object { $_.PartitionNumber -eq $q.from })[0]; Copy-DryPart $p $q.start $q.length }) } else { @(foreach ($p in $from.parts) { Copy-DryPart $p $p.Offset $(if ($a.grow -eq $p.PartitionNumber) { $d.Size - $p.Offset - 1048576 } else { $p.Size }) }) }
                Set-DryStyle $d $(if ($a.options.style) { 'GPT' } else { $from.style })
                if ($a.options.efi) { $new = @($new) + @(New-DryPart ($d.Size - 1048576 - $a.options.efi) $a.options.efi 'FAT32' '' 'System') }
                Set-DryParts $d $new
            }
            '^clone_part$' { $q = @($a.parts)[0]; $p = @((Get-DryDisk $a.source.disk).parts | Where-Object { $_.PartitionNumber -eq $q.from })[0]; Set-DryParts $d ($all + (Copy-DryPart $p $q.start $q.length)) }
            '^clear$' { Set-DryStyle $d $(if ($a.style -eq 'none') { 'RAW' } else { $a.style.ToUpperInvariant() }); Set-DryParts $d @() }
            '^layout$' {
                if ($a.from_table) { $new = @(, @($a.from_table, $all))[0]; $x = ConvertFrom-Json ([IO.File]::ReadAllText($a.from_table)); Set-DryParts $d @(foreach ($q in $x.parts) { New-DryPart $q.o $q.s '' '' }); break }
                $at = 1048576; $new = @(); $free = $d.Size - 2097152
                foreach ($q in $a.parts) { $size = if ($q.size) { $q.size } elseif ($q.share) { [uint64]([Math]::Floor($free * $q.share / 100 / 1048576) * 1048576) } else { [uint64]([Math]::Floor(($d.Size - $at) / 1048576) - 1) * 1048576 }
                    $new += New-DryPart $at $size $(if ($q.fs) { 'FAT32' } else { '' }) "$($q.label)" $(switch ($q.type) { 'efi' { 'System' } 'msr' { 'Reserved' } default { 'Basic' } }); $at += $size }
                Set-DryStyle $d $a.style.ToUpperInvariant()
                Set-DryParts $d $new
            }
            '^format_fat32$' { $q = New-DryPart $p.Offset $p.Size 'FAT32' "$($a.label)"; $p.dir = $q.dir; $p.fs = 'FAT32'; $p.label = $q.label; if ($a.cluster) { $p.cluster = $a.cluster } }
            '^edit$' { foreach ($x in $a.edits) { $q = @($all | Where-Object { $_.Offset -eq $x.start })[0]; if (-not $q) { return New-DryError 'number' }; if ($x.guid) { $q.Guid = "{$([guid]::NewGuid())}" }; if ($null -ne $x.hidden) { $q.IsHidden = $x.hidden }; if ($null -ne $x.active) { $q.IsActive = $x.active } } }
            '^erase$' {
                if ($a.what -eq 'disk') { Set-DryStyle $d 'RAW'; Set-DryParts $d @(); [CqFile]::Write($d.Location, 0, (New-Object byte[] 4096)) }
                elseif ($p) { $p.fs = ''; $p.label = '' }
                $bytes = if ($p) { $p.Size } else { $d.Size }
                $more = @{ result = 'complete'; checked = $true; level = 'clear'; bytes = $bytes; passes = $a.passes; bytes_written = $bytes * $a.passes; bad_count = 0; start = 'a'; end = 'b' }
            }
            '^table_add$' { Set-DryParts $d ($all + $script:dryLost) }
        }
        if ($a.undo) { [IO.File]::WriteAllText($a.undo, 'undo') }
        if ($a.op -eq 'undo') { [CqFile]::Write($d.Location, 512, (New-Object byte[] 512)) }
        $list += (@{ written = $true } + $more | ForEach-Object { if ($more.Count) { $x = $more.Clone(); $x.written = $true; $x } else { $_ } })
    }
    @{ event = 'done'; seconds = 1; targets = @($list) }
}
function Get-DryWriter($o) {
    $n = [int]($(if ($o.path) { $o.path } else { @($o.targets)[0].path }) -replace '^.*PhysicalDrive', '')
    $d = Get-DryDisk @{ number = $n }
    if ($o.do -eq 'identify') { return [pscustomobject]@{ event = 'done'; serials = @(); model = 'Msft Virtual Disk'; size = $d.Size; sector = $d.LogicalSectorSize; guid = $(if ($d.Guid) { $d.Guid.Trim('{}') } elseif ($d.PartitionStyle -eq 'MBR') { '1234abcd' }); style = $(switch ($d.PartitionStyle) { 'GPT' { 'gpt' } 'MBR' { 'mbr' } default { 'blank' } }); layout = 'a' * 64 } }
    if ($o.do -eq 'plan') { $sum = 0; foreach ($p in @($o.parts | Where-Object { $_ })) { $sum += [double]$p.size }; return [pscustomobject]@{ event = 'plan'; plan = 'b' * 64; can_apply = ($sum -lt $d.Size); checks = @() } }
    [pscustomobject](Invoke-DryWrite $o @($d))
}

# ---- the reads, the care, the images and the pools ----
$script:dryLost = $null
$script:dryDeleted = @{}
function Get-DryRead($o) {
    $a = $o.args
    $row = { param($h) $h.event = 'row'; $h }
    $done = { param($h) $h.event = 'done'; $h }
    if ($o.disk -and -not (Test-DryRef $o.disk)) { return New-DryError 'identity' }
    $d = if ($o.disk) { Get-DryDisk $o.disk }
    $p = if ($o.part) { $q = Get-DryPart $d $o.part; if (-not $q) { return New-DryError 'identity' }; $q }
    if ($o.op -in 'find_files', 'recover_files') {                # these have the partition in args, as in the protocol
        if ($o.part -or -not $a.part) { return New-DryError 'protocol' }
        $p = Get-DryPart $d $a.part
        if (-not $p) { return New-DryError 'identity' }
    }
    switch ($o.op) {
        'identify' { if ($script:dryBit -eq 'locked') { & $row @{ kind = 'bitlocker' } }; & $done @{ count = 2 } }
        'table' { $script:dryLost = @($d.parts)[-1]; $text = ConvertTo-Json @{ v = 1; parts = @($d.parts | ForEach-Object { @{ o = $_.Offset; s = $_.Size } }) } -Compress; & $done @{ style = $d.PartitionStyle.ToLowerInvariant(); main = 'ok'; copy = 'ok'; saved = $text } }
        'boot' { & $row @{ value = '1234-ABCD' }; & $done @{ fs = $p.fs; main = 'ok'; copy = 'same' } }
        'sectors' { & $done @{ hex = '4546492050415254' } }
        'map' { & $done @{ used = 1; files = 1 } }
        'who' { & $done @{ count = 2 } }
        'scan' { & $done @{ bad = 0; read = $d.Size } }
        'speed' { if ($a.seconds -ge 30) { return }; & $done @{ rate = 1; iops = 1 } }
        'check' { & $done @{ result = 'ok'; exit_code = 0 } }
        'fs_list' { foreach ($n in [IO.Directory]::GetDirectories($p.dir)) { & $row @{ name = [IO.Path]::GetFileName($n); kind = 'folder' } }; & $done @{ total = 1 } }
        'fs_extract' { $n = 0; foreach ($i in $a.items) { foreach ($f in [IO.Directory]::GetFiles("$($p.dir)$i", '*', 'AllDirectories')) { $n++; $to = "$($a.folder)\$($f.Substring($p.dir.Length))"; [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to)); [IO.File]::Copy($f, $to) } }; & $done @{ files = $n; failed = 0 } }
        'find_partitions' { & $row @{ start = $script:dryLost.Offset; length = $script:dryLost.Size; n = 1 }; & $done @{ count = 1 } }
        'find_files' { & $row @{ files = @(1..4 | ForEach-Object { @{ id = "x$_"; path = 'data'; name = $(@('f1.bin', 'f3.bin', 'f5.bin', 'f0.bin')[$_ - 1]); size = 5; state = 'complete' } }) }; & $done @{ count = 4; trim = $false } }
        'recover_files' { if ($a.to -eq $p.dir) { return New-DryError 'same_disk' }; foreach ($f in $script:drySeen.Keys) { if ($f.StartsWith($p.dir) -and -not [IO.File]::Exists($f)) { [IO.File]::WriteAllBytes("$($a.to)\$([IO.Path]::GetFileName($f))", $script:drySeen[$f]) } }; & $done @{ files = 4; bytes = 5; bad = 0 } }
        'shadow' { foreach ($v in $a.volumes) { & $row @{ volume = $v; path = '\\?\GLOBALROOT\Device\HarddiskVolumeShadowCopy7' } } }
        'image_make' { $s = Get-DryDisk $a.source.disk; $script:dryImage = @{ style = $s.PartitionStyle; parts = @($s.parts) }; [IO.File]::WriteAllText($a.target.path, 'image'); & $done @{ written = $true; checked = $true; bad = 0 } }
        'image_compare' { & $done @{ same = $true; different = 0 } }
        'write_plan' { Get-DryWritePlan $a }
        'write_apply' { $x = $script:dryWrite; $script:dryWrite = $null; $t = @(foreach ($r in $x.targets) { Get-DryDisk $r }); $r = Invoke-DryWrite $x $t; if ($r.event -eq 'done') { @{ event = 'done'; seconds = 1; result = $r } } else { $r } }
        'care' { Get-DryCare $a $d $p }
        'pool' { Get-DryPool $a }
        'wipe_plan' { [pscustomobject]@{ event = 'done'; plan = 'c' * 64; can_run = $true; files = 1 } }
        'wipe_files' { foreach ($f in $a.paths) { $x = @($script:dryDisks | ForEach-Object { $_.parts } | Where-Object { "$($_.DriveLetter)" -eq $f.Substring(0, 1) })[0]; [IO.File]::Delete($x.dir + $f.Substring(3)) }; [pscustomobject]@{ event = 'done'; result = 'complete' } }
        'wipe_free' { [pscustomobject]@{ event = 'done'; result = 'complete'; removed = $true } }
        default { & $done @{ count = 0 } }
    }
}
function Get-DryCare($a, $d, $p) {
    switch ($a.do) {
        'defrag' { New-DryError 'check' }
        'devdrive' { New-DryError 'size' }
        'state' { if ($null -ne $a.offline) { $d.IsOffline = $a.offline }; if ($null -ne $a.read_only) { $d.IsReadOnly = $a.read_only }; @{ event = 'done' } }
        'bitlocker' {
            switch ($a.step) {
                'encrypt' { $script:dryBit = 'on'; $script:drySecret = $a.secret }
                'lock' { $script:dryBit = 'locked' }
                'unlock' { if ($a.secret -cne $script:drySecret) { return New-DryError 'password' }; $script:dryBit = 'on' }
                'decrypt' { $script:dryBit = 'off' }
            }
            @{ event = 'done'; state = $script:dryBit; keys = @(if ($a.step -eq 'prepare') { @{ id = '{0A0A0A0A-1111-2222-3333-444444444444}'; key = '000000-000000' } }) }
        }
        default { @{ event = 'done' } }
    }
}
function Get-DryPool($a) {
    $all = @($script:dryDisks | Where-Object { $_.there -and -not $_.IsSystem })
    if ($a.do -eq 'list') { return @{ event = 'done'; pools = @($script:dryPools); free = @($all | ForEach-Object { @{ id = $_.UniqueId; number = $_.Number; size = $_.Size } }) } }
    if ($a.step -eq 'plan') { return @{ event = 'done'; plan = '0123456789abcdef' } }
    if ($a.plan -ne '0123456789abcdef') { return New-DryError 'changed' }
    switch ($a.do) {
        'new_pool' { $script:dryPools = @(, @{ id = 'pool'; name = $a.name; disks = @($a.disks | ForEach-Object { @{ id = $_ } }); spaces = @() }) }
        'new_space' { $script:dryPools[0].spaces = @(, @{ id = 'space'; name = $a.name; layout = 'Mirror'; health = 0 }) }
        'delete_space' { $script:dryPools[0].spaces = @() }
        'delete_pool' { $script:dryPools = @() }
    }
    @{ event = 'done'; runs = $false }
}
