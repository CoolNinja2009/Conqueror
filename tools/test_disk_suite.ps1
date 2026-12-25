# Tests the disk suite (M24) with the real ConquerorAdmin.exe, ConquerorDisk.exe, ConquerorDiskWrite.exe, partmove.exe and ssdclone.exe on
# virtual disks, through the real protocol (docs/notes/disks-read-protocol.md, disks-write-protocol.md, disks-protocol.md). It needs an
# administrator. It asks nothing, shows no window and ends by itself.
#
#   tools\test_disk_suite.ps1 -Bin build\bin\Release -Out C:\results\suite.json [-Log C:\results\suite.log] [-Only 'read|clone'] [-Minutes 25]
#       Each case is one process with its own virtual disks (VHDX, or VHD with its full size) in a new folder below %TEMP%. The cases run one
#       after the other. A case that fails does not stop the next one. All programs in -Bin must come from one build: ConquerorAdmin.exe
#       has the SHA-256 of the others.
#
#   tools\test_disk_suite.ps1 -DryRun -Bin build\bin\Release -Out C:\results\dry.json
#       Without rights, and without a disk: the same cases with a false Windows and false programs. <Out>.requests gets each request.
#       tests/test_disk_suite_script.ps1 gives these requests to the real parsers.
#
# Safety:
#   1. A target is a file of this run. Get-Target (tools/test_disks.ps1) finds its disk again each time: the bus is "File Backed Virtual", the location
#      is the file, the size agrees, and it is no disk of the system.
#   2. Send-Request proves again, before each request, that each disk in it is a disk of this run. A plan keeps its disks, and its apply proves them.
#   3. The case "system" sends only plans for the disk of Windows. It has a mark that stops each other request.
#   4. The script writes no sector of a disk itself. A damage goes into the detached VHD file.
#   5. The requests hibernate, sleep and the start entries, which change the PC, are not in this script.
# The exit code is 0 when all checks pass, 1 when one fails, 2 when the test did not run.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Bin, [Parameter(Mandatory)][string]$Out, [string]$Log, [string]$Only = '.', [int]$Minutes = 25, [switch]$DryRun,
      [string]$Worker, [string]$Run)      # -Worker and -Run: the script starts itself for one case
Set-StrictMode -Version 1
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$MiB = [uint64]1048576
$Bin = (Resolve-Path -LiteralPath $Bin).ProviderPath
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
$Log = if ($Log) { $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Log) } else { "$Out.log" }
$journal = Join-Path $env:ProgramData 'Conqueror\disks\partmove.journal'
$utf8 = New-Object Text.UTF8Encoding $false
$script:results = New-Object Collections.ArrayList
$script:logFile = $Log
$script:caseName = 'main'
$script:lost = $null
$script:s = $null
$script:id = 0

# The disks of each case in MiB. d: VHDX, k: VHDX with sectors of 4096 bytes, f: VHD with its full size in the file. No two disks of one case
# have the same size, because a virtual disk has no serial number. The order is the value of the case: with too little time, the last ones do not run.
$plan = [ordered]@{
    system = @('d400'); read = @('d700'); layout = @('d3000'); erase = @('f260'); image = @('d2600', 'd3000'); clone = @('d1300', 'd1500', 'd1700', 'd900')
    mbrgpt = @('d1200', 'd1300', 'd1400'); repair = @('f300'); engine = @('d5000', 'd2300'); mbr = @('f400'); recover = @('f500'); care = @('d700'); sector = @('d700', 'k900')
    wipe = @('f320'); fat32big = @('d204800'); bitlocker = @('d800'); dynamic = @('d600'); pool = @('d3100', 'd3200', 'd3300')
}
$limit = 6                                                       # minutes for one case

# ---- the shared parts of tools/test_disks.ps1 ------------------------------------------------------------------------------------------
# Only its functions and its types: its main part never runs. That file stays as it is, and tests/test_disks_script.ps1 tests these rules.

$shared = Join-Path $PSScriptRoot 'test_disks.ps1'
$tree = [Management.Automation.Language.Parser]::ParseFile($shared, [ref]$null, [ref]$null)
$want = 'Write-Line', 'Test-That', 'Add-Note', 'Save-Results', 'Get-Target', 'Find-Target', 'Get-DiskRef', 'Get-PartsOf', 'Get-Parts', 'Get-Data', 'Get-PartRef', 'Get-Vol', 'Open-Session', 'Close-Session',
        'Test-Code', 'New-Plan', 'Invoke-Op', 'Test-Op', 'Test-System', 'Read-Journal', 'Clear-Journal', 'Test-OwnFile', 'Invoke-Diskpart', 'Add-VhdxType'
$found = @($tree.EndBlock.Statements | Where-Object { $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $want -contains $_.Name })
if ($found.Count -ne $want.Count) { throw "tools/test_disks.ps1 doesn't have all shared functions: $($found.Count) of $($want.Count)." }
foreach ($f in $found) { . ([scriptblock]::Create($f.Extent.Text)) }
if (-not $DryRun) {
    $type = $tree.Find({ param($a) $a -is [Management.Automation.Language.StringConstantExpressionAst] -and $a.Value.Contains('class CqSession') }, $true)
    Add-Type -TypeDefinition $type.Value
}

Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using Microsoft.Win32.SafeHandles;
/* A VHD file with its full size: byte n of the disk is byte n of the file. */
public static class CqVhd {
    [StructLayout(LayoutKind.Sequential)] struct Type { public int Device; public Guid Vendor; }
    [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)]
    static extern int CreateVirtualDisk(ref Type t, string path, int access, IntPtr sd, int flags, int provider, byte[] p, IntPtr o, out SafeFileHandle h);
    [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)]
    static extern int OpenVirtualDisk(ref Type t, string path, int access, int flags, IntPtr p, out SafeFileHandle h);
    [DllImport("virtdisk.dll")]
    static extern int AttachVirtualDisk(SafeFileHandle h, IntPtr sd, int flags, int provider, IntPtr p, IntPtr o);
    [DllImport("virtdisk.dll")]
    static extern int DetachVirtualDisk(SafeFileHandle h, int flags, int provider);
    static Type Kind() { return new Type { Device = 2, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; }      /* VHD, Microsoft */
    static void Good(int e) { if (e != 0) throw new System.ComponentModel.Win32Exception(e); }
    public static void Create(string path, long size) {
        var p = new byte[184];                                   /* CREATE_VIRTUAL_DISK_PARAMETERS, version 2 */
        BitConverter.GetBytes(2).CopyTo(p, 0);
        BitConverter.GetBytes(size).CopyTo(p, 24);
        BitConverter.GetBytes(512).CopyTo(p, 36);
        var t = Kind();
        SafeFileHandle h;
        Good(CreateVirtualDisk(ref t, path, 0, IntPtr.Zero, 1, 0, p, IntPtr.Zero, out h));       /* 1: the full size */
        h.Dispose();
    }
    public static void Attach(string path, bool on) {
        var t = Kind();
        SafeFileHandle h;
        Good(OpenVirtualDisk(ref t, path, on ? 0x00030000 : 0x00040000, 0, IntPtr.Zero, out h));
        using (h) Good(on ? AttachVirtualDisk(h, IntPtr.Zero, 4, 0, IntPtr.Zero, IntPtr.Zero) : DetachVirtualDisk(h, 0, 0));
    }
}
public static class CqFile {
    public static string Hash(string path) {
        using (var h = SHA256.Create()) using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 20))
            return BitConverter.ToString(h.ComputeHash(f)).Replace("-", "");
    }
    public static byte[] Read(string path, long at, int n) {
        var b = new byte[n];
        using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) {
            f.Position = at;
            int got = 0, r;
            while (got < n && (r = f.Read(b, got, n - got)) > 0) got += r;
        }
        return b;
    }
    public static void Write(string path, long at, byte[] b) {
        using (var f = new FileStream(path, FileMode.Open, FileAccess.Write, FileShare.None)) { f.Position = at; f.Write(b, 0, b.Length); f.Flush(true); }
    }
    /* The count of bytes that are not 0. */
    public static long NotZero(string path, long at, long length) {
        var b = new byte[1 << 20];
        long bad = 0;
        using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) {
            f.Position = at;
            while (length > 0) {
                int n = f.Read(b, 0, (int)Math.Min(length, b.Length));
                if (n <= 0) throw new EndOfStreamException();
                for (int i = 0; i < n; i++) if (b[i] != 0) bad++;
                length -= n;
            }
        }
        return bad;
    }
    /* How many sectors of 512 bytes start with the mark. */
    public static int Marks(string path, byte[] mark) {
        var b = new byte[1 << 20];
        int count = 0, n;
        using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            while ((n = f.Read(b, 0, b.Length)) > 0)
                for (int s = 0; s + mark.Length <= n; s += 512) {
                    int i = 0;
                    while (i < mark.Length && b[s + i] == mark[i]) i++;
                    if (i == mark.Length) count++;
                }
        return count;
    }
    public static void Marked(string path, byte[] mark, int sectors) {
        var b = new byte[512 * sectors];
        for (int s = 0; s < sectors; s++) mark.CopyTo(b, s * 512);
        using (var f = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20, FileOptions.WriteThrough)) f.Write(b, 0, b.Length);
    }
}
'@

# ---- requests ------------------------------------------------------------------------------------------------------------------------

$script:plansOnly = $false                                       # the case "system": only plans
$script:keptDisks = @{}                                          # the disks of the newest plan of each kind
function Get-RequestDisks($o) {
    $list = @()
    if ($o.disk) { $list += $o.disk }
    $a = $o.args
    if ($a) {
        if ($a.target -and $a.target -is [Collections.IDictionary] -and $a.target.Contains('number')) { $list += $a.target }      # clone of the engine
        if ($a.targets) { $list += @($a.targets) }
        if ($a.source -and $a.source.disk) { $list += $a.source.disk }
    }
    $list
}
# The disk with this number, size and style is a virtual disk of this run.
function Test-OwnNumber($ref) {
    $d = @(Get-Disk | Where-Object { $_.Number -eq $ref.number })
    if ($d.Count -ne 1 -or $d[0].BusType -ne 'File Backed Virtual' -or $d[0].IsSystem -or $d[0].IsBoot -or -not ([string]$d[0].Location).StartsWith($Run + '\', [StringComparison]::OrdinalIgnoreCase) -or $d[0].Size -ne $ref.size) {
        throw "The disk $($ref.number) isn't a virtual disk of this run. Nothing was sent."
    }
}
function Test-Request($o) {
    $a = $o.args
    $op = "$($o.op)"
    if ($op -eq 'start_entries' -or $op -eq 'win_start' -or ($op -eq 'care' -and $a.do -in 'hibernate', 'sleep', 'power')) { throw "The request $op isn't permitted in this script." }
    $change = $o.req -in 'apply', 'resume' -or $op -in 'write_apply', 'care', 'pool', 'vdisk_attach', 'image_make'
    if ($script:plansOnly) {
        if ($change -or -not ($o.req -eq 'plan' -or $op -eq 'write_plan')) { throw "This case sends only plans, not $($o.req) $op." }
        return
    }
    $kind = if ($o.req -in 'plan', 'apply') { 'engine' } else { 'writer' }
    $refs = @(Get-RequestDisks $o)
    if ($o.req -eq 'plan' -or $op -eq 'write_plan') { $script:keptDisks[$kind] = $refs }
    if ($o.req -in 'apply', 'resume' -or $op -eq 'write_apply') {
        $refs = @($script:keptDisks[$kind])
        $script:keptDisks[$kind] = $null
        if (-not $refs.Count -or -not $refs[0]) { throw 'An apply without a plan of this script.' }
    }
    foreach ($r in $refs) { Test-OwnNumber $r }
}
function Hide-Secrets([string]$line) { $line -replace '"(secret|key|password)":"[^"]*"', '"$1":"(hidden)"' }
function Send-Request($o) {
    Test-Request $o
    $line = ConvertTo-Json $o -Compress -Depth 12
    Write-Line "> $(Hide-Secrets $line)"
    if ($DryRun) { Save-DryRequest 'helper' $line }
    $script:s.Send($line)
}
function Receive-Event([int]$want, [int]$seconds) {
    $until = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $until) {
        $line = $script:s.Receive(500)
        if ($null -eq $line) { continue }
        if ($line.Length -lt 6000) { Write-Line "< $(Hide-Secrets $line)" } else { Write-Line "< $(Hide-Secrets $line.Substring(0, 2000)) ... $($line.Length) characters" }
        $e = ConvertFrom-Json $line
        if (-not $want -or (($e.PSObject.Properties.Name -contains 'id') -and $e.id -eq $want)) { return $e }
    }
    throw "No event for $want in $seconds s."
}
function Get-Text($e) { $t = Hide-Secrets (ConvertTo-Json $e -Compress -Depth 8); if ($t.Length -gt 900) { $t.Substring(0, 900) } else { $t } }
function Get-ReadPart($p) { [ordered]@{ number = [int]$p.PartitionNumber; start = [uint64]$p.Offset; length = [uint64]$p.Size } }

# One read, or one request in the form of a read. The answer: the last event with the member `rows`.
function Invoke-Read([string]$op, $diskRef, $partRef, $values, [int]$seconds = 120) {
    foreach ($try in 1..40) {
        $script:id++
        $o = [ordered]@{ v = 1; id = $script:id; req = 'read'; op = $op }
        if ($diskRef) { $o.disk = $diskRef }
        if ($partRef) { $o.part = $partRef }
        $o.args = if ($values) { $values } else { @{} }
        Send-Request $o
        $rows = New-Object Collections.ArrayList
        do {
            $e = Receive-Event $script:id $seconds
            if ($e.event -eq 'row') { [void]$rows.Add($e) }
        } while ($e.event -in 'row', 'progress')
        if (-not (Test-Code $e 'busy')) { break }
        Start-Sleep -Milliseconds 500
    }
    Add-Member -InputObject $e rows @($rows) -Force
    $e
}
function Test-Read([string]$what, [string]$op, $t, $part, $values, [scriptblock]$good, [int]$seconds = 120) {
    $r = Invoke-Read $op (Get-DiskRef (Get-Target $t)) $(if ($part) { Get-ReadPart $part }) $values $seconds
    $ok = $r.event -eq 'done'
    if ($ok -and $good) { $ok = [bool](& $good $r) }
    Test-That $what $ok $(if ($ok) { '' } else { Get-Text $r })
    $r
}

# A plan of the writer. $source: a target, @{ image = path } or nothing. $values: the other members of the request.
function New-WritePlan([string]$op, $source, $targets, $values, $sourceRef, $targetRefs) {
    $a = [ordered]@{ op = $op }
    if ($sourceRef) { $a.source = [ordered]@{ disk = $sourceRef } }
    elseif ($source -and $source.image) { $a.source = $source }
    elseif ($source) { $a.source = [ordered]@{ disk = (Get-DiskRef (Get-Target $source)) } }
    # a list with one member stays a list only with a direct assignment
    $refs = @(if ($targetRefs) { $targetRefs } else { foreach ($t in @($targets)) { Get-DiskRef (Get-Target $t) } })
    $a.targets = $refs
    if ($values) { foreach ($k in $values.Keys) { $a[$k] = $values[$k] } }
    Invoke-Read 'write_plan' $null $null $a 300
}
# Plans and applies. The answer: the last event.
function Invoke-Write([string]$op, $source, $targets, $values, [int]$seconds = 300) {
    $p = New-WritePlan $op $source $targets $values
    if ($p.event -ne 'done' -or -not $p.can_apply) { return $p }
    foreach ($t in @($targets)) { [void](Get-Target $t) }        # the proof, right before the write. Send-Request proves the numbers.
    $e = Invoke-Read 'write_apply' $null $null ([ordered]@{ write = [int]$p.write }) $seconds
    foreach ($r in @($e.rows | Where-Object { $_.warning })) { Add-Note "$op warns" "$($r.warning)" }
    Add-Member -InputObject $e plan $p.plan -Force
    $e
}
function Test-Write([string]$what, [string]$op, $source, $targets, $values, [int]$seconds = 300) {
    $e = Invoke-Write $op $source $targets $values $seconds
    # a clone can be complete for one target and fail for the other
    $ok = $e.event -eq 'done' -and $e.result -and -not @($e.result.targets | Where-Object { $_.failed -or $_.written -eq $false }).Count
    Test-That $what $ok $(if ($ok) { "$($e.seconds) s" } else { Get-Text $e })
    $script:lastWrite = $e
    $ok
}
function Test-NoWrite([string]$what, $p, [string]$code) {
    $no = ($p.event -eq 'error' -and (-not $code -or $p.code -eq $code)) -or ($p.event -eq 'done' -and $p.can_apply -eq $false -and (-not $code -or @($p.plan.checks | Where-Object { $_.id -eq $code -and $_.status -eq 'fail' }).Count))
    Test-That $what $no $(if ($p.event -eq 'error') { "$($p.code): $($p.message)" } else { Get-Text $p })
}
function Invoke-Care($t, $part, $values, [int]$seconds = 180) { Invoke-Read 'care' (Get-DiskRef (Get-Target $t)) $(if ($part) { Get-ReadPart $part }) $values $seconds }

# ---- the disk writer without the helper ------------------------------------------------------------------------------------------------
# The helper refuses a target without a serial number and a GUID. An MBR disk in a virtual disk has neither, so its cases start the writer directly,
# as the helper does it: identify, plan, proof, apply.

function Start-Tool([string]$exe, [string]$arguments, [string]$in, [int]$seconds) {
    $i = New-Object Diagnostics.ProcessStartInfo $exe, $arguments
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardOutput = $true; $i.RedirectStandardInput = $true; $i.RedirectStandardError = $true
    $p = [Diagnostics.Process]::Start($i)
    $text = $p.StandardOutput.ReadToEndAsync()
    $err = $p.StandardError.ReadToEndAsync()
    if ($in) { $b = $utf8.GetBytes($in + "`n"); $p.StandardInput.BaseStream.Write($b, 0, $b.Length); $p.StandardInput.BaseStream.Flush() }
    # the end of the input stops a job of the writer, so it stays open until the program ends
    $ended = $p.WaitForExit($seconds * 1000)
    if (-not $ended) { $p.StandardInput.Close(); if (-not $p.WaitForExit(30000)) { $p.Kill() } }
    [pscustomobject]@{ code = $(if ($ended) { $p.ExitCode } else { -1 }); text = "$(if ($text.Wait(10000)) { $text.Result })$(if ($err.Wait(10000)) { $err.Result })" }
}
function Invoke-Program([string]$line) {
    Write-Line "writer> $line"
    if ($DryRun) { Save-DryRequest 'writer' $line; return Get-DryWriter (ConvertFrom-Json $line) }
    $r = Start-Tool (Join-Path $Bin 'ConquerorDiskWrite.exe') '' $line 300
    $last = $null
    foreach ($l in $r.text -split "`r?`n") { if ($l.StartsWith('{')) { $x = ConvertFrom-Json $l; if ($x.event -ne 'progress') { Write-Line "writer< $l"; $last = $x } } }
    if (-not $last) { throw "The writer gave no answer: $($r.code) $($r.text)" }
    $last
}
function Invoke-Direct($t, $values) {
    $d = Get-Target $t
    $path = "\\.\PhysicalDrive$($d.Number)"
    $f = Invoke-Program (ConvertTo-Json ([ordered]@{ v = 1; do = 'identify'; path = $path }) -Compress)
    if ($f.event -ne 'done') { return $f }
    if ([uint64]$f.size -ne $t.size) { throw 'The writer sees another disk.' }
    $expect = [ordered]@{ serial = "$(@($f.serials)[0])"; model = $f.model; size = [uint64]$f.size; sector = [int]$f.sector; guid = $f.guid; style = $f.style; layout = $f.layout }
    $o = [ordered]@{ v = 1; do = 'plan'; op = $values.op; targets = @([ordered]@{ path = $path; expect = $expect }) }
    foreach ($k in $values.Keys) { if ($k -ne 'op') { $o[$k] = $values[$k] } }
    $p = Invoke-Program (ConvertTo-Json $o -Compress -Depth 12)
    if ($p.event -ne 'plan' -or -not $p.can_apply -or @($p.checks | Where-Object { $_.status -eq 'fail' }).Count) { return $p }
    if ((Get-Target $t).Number -ne $d.Number) { throw 'The target got another number.' }      # the proof, right before the write
    Test-OwnNumber (Get-DiskRef (Get-Target $t))
    $o.do = 'apply'
    $o.plan = $p.plan
    $e = Invoke-Program (ConvertTo-Json $o -Compress -Depth 12)
    if (-not $DryRun) { Start-Sleep -Milliseconds 700; try { Update-Disk -Path (Get-Target $t).Path -ErrorAction Stop } catch { } }
    $e
}
function Test-Direct([string]$what, $t, $values) {
    $e = Invoke-Direct $t $values
    Test-That $what ($e.event -eq 'done') $(if ($e.event -eq 'done') { "$($e.seconds) s" } else { Get-Text $e })
    $e.event -eq 'done'
}
# A repair. With a damaged table Windows can show the disk without its GUID: then the helper must refuse it, and the writer alone does the work.
function Test-Repair([string]$what, $t, $values) {
    $op = $values.op
    $v = [ordered]@{}
    foreach ($k in $values.Keys) { if ($k -ne 'op') { $v[$k] = $values[$k] } }
    $e = Invoke-Write $op $null $t $v
    if (Test-Code $e 'identity') { Add-Note $what 'The disk has no identity with this damage, so the helper refused it. The writer works alone here.'; return Test-Direct $what $t $values }
    # Windows can repair a damage itself when it mounts the disk: then there is nothing to repair, and the caller tests the bytes
    $good = $e.event -eq 'done' -and $e.can_apply -eq $false -and @($e.plan.checks | Where-Object { $_.id -eq 'good' }).Count
    if ($good) { Add-Note $what 'Windows repaired this before Conqueror could.'; return $true }
    $ok = $e.event -eq 'done' -and [bool]$e.result
    Test-That $what $ok $(if ($ok) { "$($e.seconds) s" } else { Get-Text $e })
    $ok
}

# ---- disks and files -----------------------------------------------------------------------------------------------------------------

function New-SuiteDisk([string]$case, [int]$i) {
    $w = [string]$plan[$case][$i]
    @{ kind = 'vhd'; how = $w[0]; file = "$Run\$case$i.$(if ($w[0] -eq 'f') { 'vhd' } else { 'vhdx' })"; size = [uint64]$w.Substring(1) * $MiB }
}
function New-DiskFile($t) {
    Test-OwnFile $t.file
    if ($DryRun) { New-DryDisk $t; return }
    if ($t.how -eq 'f') { [CqVhd]::Create($t.file, [long]$t.size) } else { Add-VhdxType; [CqVhdx]::Create($t.file, [long]$t.size, $(if ($t.how -eq 'k') { 4096 } else { 512 })) }
}
function Set-Attached($t, [bool]$on) {
    Test-OwnFile $t.file
    if ($DryRun) { Set-DryAttached $t $on; return }
    $word = if ($on) { 'attach' } else { 'detach' }
    try { if ($t.file.EndsWith('.vhd')) { [CqVhd]::Attach($t.file, $on) } else { Add-VhdxType; [CqVhdx]::Attach($t.file, $on) }; Write-Line "$word $($t.file)" } catch {
        Write-Line "$word with the functions of Windows failed ($_), so diskpart does it"
        Invoke-Diskpart @("select vdisk file=`"$($t.file)`"", "$word vdisk")
    }
    foreach ($i in 1..60) {
        if ((@(Get-Disk | Where-Object { $_.Location -eq $t.file }).Count -eq 1) -eq $on) { return }
        Start-Sleep -Milliseconds 250
    }
    throw "Windows didn't $word the disk."
}
# Is this file a disk now? Get-Disk does not show a disk that is in a storage pool, so the question goes to the file.
function Test-Attached([string]$file) {
    if ($DryRun) { return @(Get-Disk | Where-Object { $_.Location -eq $file }).Count -gt 0 }
    (Test-Path -LiteralPath $file) -and [bool](Get-DiskImage -ImagePath $file -ErrorAction Stop).Attached
}
# The disk with the bytes of its file: Windows writes all that it has, and reads all again.
function Invoke-Detached($t, [scriptblock]$code) {
    Set-Attached $t $false
    try { & $code } finally { Set-Attached $t $true }
}
# The volume of a partition of a target, by its own name: "\\?\Volume{...}\". No drive letter, so no program of the user sees the files.
function Get-Root($t, $part) {
    $d = Get-Target $t
    $p = @(Get-PartsOf $d | Where-Object { $_.Offset -eq $part.Offset })
    if ($p.Count -ne 1) { throw "No partition starts at $($part.Offset)." }
    $v = Get-Vol $p[0]
    if ((Get-Target $t).Number -ne $d.Number) { throw 'The target got another number.' }
    if (-not $DryRun -and $v.Path -notmatch '^\\\\\?\\Volume\{[0-9a-fA-F-]{36}\}\\$') { throw "The volume has the name $($v.Path)." }
    $v.Path
}
function Get-At($t, [uint64]$offset) { @(Get-Parts $t | Where-Object { $_.Offset -eq $offset })[0] }
function New-Files([string]$root, [int]$mb, [string]$folder = 'data') {
    $rng = New-Object Security.Cryptography.RNGCryptoServiceProvider
    $b = New-Object byte[] $(if ($DryRun) { 1024 } else { 1048576 })
    [void][IO.Directory]::CreateDirectory("$root$folder\sub")
    $list = @{}
    for ($i = 0; $mb -gt 0; $i++) {
        $n = [Math]::Min($mb, 1 + ($i * 3) % 8)
        $mb -= $n
        $name = if ($i % 2) { "$folder\f$i.bin" } else { "$folder\sub\f$i.bin" }
        $f = New-Object IO.FileStream "$root$name", 'Create', 'Write', 'None', 1048576, 'WriteThrough'
        try { for ($k = 0; $k -lt $n; $k++) { $rng.GetBytes($b); $f.Write($b, 0, $b.Length) } } finally { $f.Dispose() }
        $list[$name] = [CqFile]::Hash("$root$name")
    }
    $list
}
function Test-Files([string]$what, [string]$root, $list) {
    $bad = @($list.Keys | Where-Object { -not [IO.File]::Exists("$root$_") -or [CqFile]::Hash("$root$_") -ne $list[$_] })
    Test-That $what ($bad.Count -eq 0 -and $list.Count -gt 0) $(if ($bad.Count) { "different: $($bad -join ', ')" } else { "$($list.Count) files" })
}
# The files are somewhere below this folder. The names of folders can be new.
function Test-Contents([string]$what, [string]$root, $list, [string[]]$folders = @('')) {
    $have = @{}
    foreach ($s in $folders) { if ([IO.Directory]::Exists("$root$s")) { foreach ($f in [IO.Directory]::GetFiles("$root$s", '*.bin', $(if ($s) { 'AllDirectories' } else { 'TopDirectoryOnly' }))) { $have[[CqFile]::Hash($f)] = 1 } } }
    $bad = @($list.Keys | Where-Object { -not $have[$list[$_]] })
    Test-That $what ($bad.Count -eq 0 -and $list.Count -gt 0) $(if ($bad.Count) { "missing: $($bad -join ', ')" } else { "$($list.Count) files" })
}
function Get-Folders([string]$root) { @([IO.Directory]::GetDirectories($root) | ForEach-Object { [IO.Path]::GetFileName($_) } | Where-Object { $_ -notin 'System Volume Information', '$RECYCLE.BIN' }) }
# A check of the file system that changes nothing.
function Test-Volumes([string]$when, $t) {
    foreach ($p in @(Get-Data $t | Where-Object { $_.Type -ne 'Unknown' })) {      # Windows has no volume for a partition of Linux
        $v = Get-Vol $p
        if ("$($v.FileSystem)" -in '', 'RAW') { continue }
        try { Write-VolumeCache -Path $v.Path -ErrorAction Stop } catch { }
        if ($v.FileSystem -eq 'NTFS') { try { $r = [string](Repair-Volume -Path $v.Path -Scan -ErrorAction Stop) } catch { $r = "$_" }; Test-That "$when, partition $($p.PartitionNumber): NTFS has no errors" ($r -eq 'NoErrorsFound') $r; continue }
        $r = if ($DryRun) { @{ code = 0; text = '' } } else { Start-Tool "$env:SystemRoot\System32\chkdsk.exe" $v.Path.TrimEnd('\') $null 90 }
        Test-That "$when, partition $($p.PartitionNumber): $($v.FileSystem) has no errors" ($r.code -eq 0) $(if ($r.code) { "chkdsk $($r.code) $($r.text)" })
    }
}
# A GPT disk with these partitions: @{ at (MiB); mb; fs; label; letter }. The helper makes them.
function New-Disk($t, $parts) {
    if (-not (Test-Op 'prepare: setup' $t 'setup' $null ([ordered]@{ style = 'gpt'; fs = 'exFAT'; label = 'All' }))) { throw 'The disk has no layout.' }
    if (-not (Test-Op 'prepare: delete' $t 'delete' @(Get-Data $t)[0] $null)) { throw 'The disk has no layout.' }
    [IO.File]::WriteAllText("$Run\$([IO.Path]::GetFileName($t.file)).guid", (Get-DiskRef (Get-Target $t)).guid)      # the end of the run knows our journal
    foreach ($q in $parts) {
        $letter = if ($q.letter) { $q.letter } else { 'none' }
        if (-not (Test-Op "prepare: create $($q.label)" $t 'create' $null ([ordered]@{ offset = $q.at * $MiB; size = $q.mb * $MiB; fs = $q.fs; label = $q.label; letter = $letter }))) { throw 'The disk has no layout.' }
    }
}
function Get-Letter($t, $part) {
    $d = Get-Target $t
    $p = @(Get-PartsOf $d | Where-Object { $_.Offset -eq $part.Offset })
    $c = if ($p.Count -eq 1) { $p[0].DriveLetter }
    if (-not $c) { throw "The partition at $($part.Offset) has no letter." }
    $back = @(Get-Partition -DriveLetter $c -ErrorAction Stop)
    if ($back.Count -ne 1 -or $back[0].DiskNumber -ne $d.Number -or $back[0].Offset -ne $part.Offset) { throw "The letter $c is of another partition." }
    [string]$c
}
function Get-Certificate { $x = @($script:lastWrite.result.targets)[0]; $x }

# ---- the cases ----------------------------------------------------------------------------------------------------------------------

# The disk of Windows gets only plans, and our disks prove the rules for an identity.
function Test-SystemPlans($t) {
    $x = $t[0]
    $blank = Get-DiskRef (Get-Target $x)
    $p = New-WritePlan 'clear' $null $x @{ style = 'gpt' }
    Test-NoWrite 'a blank disk without an identity is no target' $p 'identity'
    New-Disk $x @(, @{ at = 1; mb = 300; fs = 'NTFS'; label = 'Own' })
    $ref = Get-DiskRef (Get-Target $x)
    foreach ($change in @(@{ size = $ref.size + 512 }, @{ serial = 'OTHER' }, @{ model = 'Other' }, @{ guid = [guid]::NewGuid().ToString() }, @{ style = 'mbr' })) {
        $bad = [ordered]@{}
        foreach ($k in $ref.Keys) { $bad[$k] = $ref[$k] }
        foreach ($k in $change.Keys) { $bad[$k] = $change[$k] }
        $script:plansOnly = $true                                # these requests name no true disk, and nothing but a plan goes out
        $p = New-WritePlan 'clear' $null $null @{ style = 'gpt' } $null $bad
        $script:plansOnly = $false
        Test-NoWrite "clear with another $($change.Keys) is refused" $p
    }
    $script:plansOnly = $true
    Test-System
    $c = Get-Partition -DriveLetter $env:SystemDrive[0]
    $sys = Get-DiskRef (Get-Disk -Number $c.DiskNumber)
    $place = [ordered]@{ number = [int]$c.PartitionNumber; start = [uint64]$c.Offset }
    $undo = "$Run\system.undo"
    $o = [ordered]@{ mode = 'used'; new_ids = $true; check = $true }
    $plans = @(@('clear', @{ style = 'gpt' }), @('clear', @{ style = 'none' }), @('layout', [ordered]@{ style = 'gpt'; parts = @(, [ordered]@{ type = 'data' }) }), @('erase', [ordered]@{ what = 'disk'; method = 'zeros'; passes = 1; verify = 'none' }),
               @('erase', [ordered]@{ what = 'gaps'; method = 'zeros'; passes = 1; verify = 'none' }), @('erase', [ordered]@{ what = 'partition'; method = 'zeros'; passes = 1; verify = 'none'; number = $place.number; start = $place.start }),
               @('format_fat32', [ordered]@{ number = $place.number; start = $place.start; label = 'NO' }), @('serial', [ordered]@{ number = $place.number; start = $place.start; serial = 'new' }),
               @('edit', [ordered]@{ edits = @(, [ordered]@{ number = $place.number; start = $place.start; name = 'NO' }) }), @('gpt_repair', [ordered]@{ keep = $null; undo = $undo }), @('mbr_code', @{ undo = $undo }),
               @('boot_repair', [ordered]@{ number = $place.number; start = $place.start; from = 'backup'; undo = $undo }), @('undo', @{ file = $undo }), @('logical', [ordered]@{ number = $place.number; start = $place.start; to = 'logical' }))
    foreach ($q in $plans) { Test-NoWrite "$($q[0]) $($q[1].what)$($q[1].style) of the system disk is refused" (New-WritePlan $q[0] $null $null $q[1] $null $sys) }
    Test-NoWrite 'a clone to the system disk is refused' (New-WritePlan 'clone' $null $null @{ options = $o } $ref $sys)
    Test-NoWrite 'a clone to the source is refused' (New-WritePlan 'clone' $null $null @{ options = $o } $ref $ref)
    $script:plansOnly = $false
    Test-That 'no file for old sectors is there' (-not (Test-Path -LiteralPath $undo))
}

function Test-Reads($t) {
    $x = $t[0]
    New-Disk $x @(@{ at = 1; mb = 400; fs = 'NTFS'; label = 'One' }, @{ at = 401; mb = 200; fs = 'exFAT'; label = 'Two' })
    $p = @(Get-Data $x)
    $files = New-Files (Get-Root $x $p[0]) 24
    $more = New-Files (Get-Root $x $p[1]) 12
    [void](Test-Read 'facts' 'facts' $x)
    [void](Test-Read 'identify finds two partitions' 'identify' $x $null $null { param($r) $r.count -ge 2 })
    [void](Test-Read 'the table is good, with its copy and a saved text' 'table' $x $null @{ save = $true } { param($r) $r.style -eq 'gpt' -and $r.main -eq 'ok' -and $r.copy -eq 'ok' -and $r.saved })
    [void](Test-Read 'the boot sector of NTFS is good, and its copy is the same' 'boot' $x $p[0] $null { param($r) $r.main -eq 'ok' -and $r.copy -eq 'same' })
    [void](Test-Read 'the boot sector of exFAT is good' 'boot' $x $p[1] $null { param($r) $r.main -eq 'ok' })
    [void](Test-Read 'sector 1 has the mark of a GPT' 'sectors' $x $null ([ordered]@{ offset = 512; length = 512 }) { param($r) $r.hex -like '4546492050415254*' })
    try { Write-VolumeCache -Path (Get-Vol $p[0]).Path -ErrorAction Stop } catch { }      # the map reads the disk, not the memory of Windows
    [void](Test-Read 'the map of NTFS shows files' 'map' $x $p[0] @{ cells = 256 } { param($r) $r.used -gt 0 -and $r.files -gt 0 })
    [void](Test-Read 'the map of exFAT shows files' 'map' $x $p[1] @{ cells = 256 } { param($r) $r.used -gt 0 })
    [void](Test-Read 'who names the owner of two sectors' 'who' $x $null @{ ranges = @([ordered]@{ offset = 0; length = 512 }, [ordered]@{ offset = $p[0].Offset; length = 512 }) } { param($r) $r.count -ge 2 })
    [void](Test-Read 'a scan reads the whole disk without an error' 'scan' $x $null @{ mode = 'read' } { param($r) $r.bad -eq 0 -and $r.read -ge $x.size - $MiB } 240)
    [void](Test-Read 'a speed test gives a rate' 'speed' $x $null ([ordered]@{ kind = 'sequential'; seconds = 2 }) { param($r) $r.rate -gt 0 })
    [void](Test-Read 'a random speed test gives a time' 'speed' $x $null ([ordered]@{ kind = 'random'; seconds = 2; depth = 4 }) { param($r) $r.iops -gt 0 })
    [void](Test-Read 'nobody uses the disk' 'users' $x)
    [void](Test-Read 'the disk starts no PC' 'media_check' $x $null $null { param($r) -not $r.uefi -and -not $r.bios })
    $r = Invoke-Read 'smart' (Get-DiskRef (Get-Target $x))
    Test-That 'smart answers, or says that this disk has none' ($r.event -in 'done', 'error') $(if ($r.event -eq 'error') { $r.code })
    $r = Invoke-Read 'check' (Get-DiskRef (Get-Target $x)) (Get-ReadPart $p[0])
    Test-That 'the check of the file system answers' ($r.event -eq 'done' -and $r.result -ne 'errors' -or $r.event -eq 'error' -and $r.code -ne 'protocol') "$($r.event) $($r.result) $($r.code) $($r.exit_code)"
    $k = 0
    foreach ($q in @($p[0], $files), @($p[1], $more)) {
        $k++
        [void](Test-Read "the list of the files of partition $k" 'fs_list' $x $q[0] ([ordered]@{ folder = ''; from = 0; count = 100 }) { param($r) @($r.rows | Where-Object { $_.name -eq 'data' }).Count -eq 1 })
        [void][IO.Directory]::CreateDirectory("$Run\out$k")
        [void](Test-Read "a copy of the files of partition $k" 'fs_extract' $x $q[0] ([ordered]@{ items = @('data'); folder = "$Run\out$k"; conflict = 'skip' }) { param($r) $r.failed -eq 0 -and $r.files -eq $q[1].Count })
        Test-Files "the copies of partition $k are correct" "$Run\out$k\" $q[1]
    }
    # a stop: the answer comes, and the next read works
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'read'; op = 'speed'; disk = (Get-DiskRef (Get-Target $x)); args = [ordered]@{ kind = 'sequential'; seconds = 30 } })
    Start-Sleep -Milliseconds 800
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'read_stop' })
    do { $e = Receive-Event $script:id 30 } while ($e.event -in 'row', 'progress')
    Test-That 'a stop ends a read' ($e.event -eq 'stopped') $e.event
    Test-Volumes 'after the reads' $x
}

function Test-Layouts($t) {
    $x = $t[0]
    New-Disk $x @(, @{ at = 1; mb = 60; fs = 'exFAT'; label = 'Old' })
    # partitions of Linux: a data partition without a file system gets a letter, and then Explorer asks to format it
    [void](Test-Write 'a layout of two empty partitions' 'layout' $null $x ([ordered]@{ style = 'gpt'; parts = @([ordered]@{ size = 500 * $MiB; type = 'linux'; name = 'One' }, [ordered]@{ size = 300 * $MiB; type = 'linux'; name = 'Two' }) }))
    $before = @(Get-Data $x | ForEach-Object { "$($_.Offset) $($_.Size) $($_.Guid)" })
    $saved = "$Run\table.json"
    $r = Test-Read 'the table as a text' 'table' $x $null @{ save = $true } { param($r) $r.saved }
    [IO.File]::WriteAllText($saved, "$($r.saved)", $utf8)

    [void](Test-Write 'a new layout' 'layout' $null $x ([ordered]@{ style = 'gpt'; parts = @([ordered]@{ size = 200 * $MiB; type = 'efi'; name = 'EFI'; fs = 'fat32'; label = 'EFI' }, [ordered]@{ size = 16 * $MiB; type = 'msr' },
                                                                                                     [ordered]@{ share = 50; type = 'data'; name = 'Data one'; fs = 'fat32'; label = 'ONE' }, [ordered]@{ type = 'linux'; name = 'Rest' }) }))
    $p = @(Get-Parts $x)
    Test-That 'the layout has four partitions with their types' ($p.Count -eq 4 -and $p[0].Type -eq 'System' -and $p[1].Type -eq 'Reserved' -and $p[0].Size -eq 200 * $MiB) "$($p.Count): $($p.Type -join ' ')"
    if ($p.Count -ne 4) { return }
    $one = $p[2]
    $v = Get-Vol $one
    Test-That 'the data partition has FAT32 and its name' ($v.FileSystem -eq 'FAT32' -and $v.FileSystemLabel -eq 'ONE') "$($v.FileSystem) $($v.FileSystemLabel)"
    $files = New-Files (Get-Root $x $one) 20
    Test-Volumes 'after the layout' $x

    $guid = $one.Guid
    [void](Test-Write 'a new name, GUID and mark of a partition' 'edit' $null $x @{ edits = @(, [ordered]@{ number = [int]$one.PartitionNumber; start = [uint64]$one.Offset; name = 'New name'; guid = 'new'; hidden = $true }) })
    $q = Get-At $x $one.Offset
    Test-That 'the partition has another GUID and is hidden' ($q -and $q.Guid -ne $guid -and $q.IsHidden) "$($q.Guid) $($q.IsHidden)"
    [void](Test-Write 'the mark goes away' 'edit' $null $x @{ edits = @(, [ordered]@{ number = [int]$q.PartitionNumber; start = [uint64]$q.Offset; hidden = $false }) })
    [void](Test-Write 'the serial number of the volume' 'serial' $null $x ([ordered]@{ number = [int]$q.PartitionNumber; start = [uint64]$q.Offset; serial = '1234-ABCD' }))
    [void](Test-Read 'the boot sector has the new serial number' 'boot' $x $q $null { param($r) @($r.rows | Where-Object { "$($_.value)" -match '1234-?ABCD|305441741' }).Count -gt 0 })
    Test-Files 'the files are correct after the edits' (Get-Root $x $q) $files

    [void](Test-Write 'a FAT32 format with clusters of 4096 bytes' 'format_fat32' $null $x ([ordered]@{ number = [int]$q.PartitionNumber; start = [uint64]$q.Offset; label = 'AGAIN'; cluster = 4096; full = $false }))
    $v = Get-Vol $q
    Test-That 'the volume is new and empty' ($v.FileSystem -eq 'FAT32' -and $v.FileSystemLabel -eq 'AGAIN' -and ($DryRun -or $v.AllocationUnitSize -eq 4096) -and -not [IO.Directory]::Exists("$(Get-Root $x $q)data")) "$($v.FileSystem) $($v.FileSystemLabel) $($v.AllocationUnitSize)"
    $files = New-Files (Get-Root $x $q) 10
    Test-Files 'the new volume takes files' (Get-Root $x $q) $files
    Test-Volumes 'after the format' $x

    [void](Test-Write 'the layout of a saved table' 'layout' $null $x @{ from_table = $saved })
    $after = @(Get-Data $x)
    Test-That 'the partitions have the places of the saved table' ($after.Count -eq 2 -and @($after | Where-Object { $a = $_; -not @($before | Where-Object { $_.StartsWith("$($a.Offset) $($a.Size) ") }).Count }).Count -eq 0) "$(@($after | ForEach-Object { "$($_.Offset) $($_.Size)" }) -join ', ')"
    [void](Test-Write 'clear: an empty GPT' 'clear' $null $x @{ style = 'gpt' })
    Test-That 'the table is empty' ((Get-Target $x).PartitionStyle -eq 'GPT' -and @(Get-Data $x).Count -eq 0)
    Test-NoWrite 'a layout that is larger than the disk is refused' (New-WritePlan 'layout' $null $x ([ordered]@{ style = 'gpt'; parts = @(, [ordered]@{ size = 9000 * $MiB; type = 'data' }) }))
    [void](Test-Write 'clear: no table' 'clear' $null $x @{ style = 'none' })
    Test-That 'the disk is blank' ((Get-Target $x).PartitionStyle -eq 'RAW')
}

function Test-Erase($t) {
    $x = $t[0]
    New-Disk $x @(@{ at = 1; mb = 100; fs = 'NTFS'; label = 'Gone' }, @{ at = 121; mb = 100; fs = 'exFAT'; label = 'Stays' })
    $p = @(Get-Data $x)
    [void](New-Files (Get-Root $x $p[0]) 30)
    $files = New-Files (Get-Root $x $p[1]) 20
    [void](Test-Write 'the erase of a partition with zeros' 'erase' $null $x ([ordered]@{ what = 'partition'; method = 'zeros'; passes = 1; verify = 'full'; number = [int]$p[0].PartitionNumber; start = [uint64]$p[0].Offset }))
    $c = Get-Certificate
    Test-That 'its certificate is complete' ($c.result -eq 'complete' -and $c.checked -and $c.level -eq 'clear' -and $c.bytes -eq $p[0].Size -and $c.start -and $c.end) (Get-Text $c)
    $script:n = -1
    Invoke-Detached $x { $script:n = [CqFile]::NotZero($x.file, $p[0].Offset, $p[0].Size) }
    Test-That 'the file of the disk has only zeros there' ($script:n -eq 0) "$script:n other bytes"
    Test-Files 'the other partition has its files' (Get-Root $x $p[1]) $files
    [void](Test-Write 'the erase of the gaps with random data' 'erase' $null $x ([ordered]@{ what = 'gaps'; method = 'random'; passes = 1; verify = 'full' }))
    Invoke-Detached $x { $script:n = [CqFile]::NotZero($x.file, 101 * $MiB, 20 * $MiB) }
    Test-That 'the gap has random data' ($DryRun -or $script:n -gt 20 * 1000000) "$script:n bytes are not 0"
    Test-Files 'the other partition still has its files' (Get-Root $x $p[1]) $files
    Test-Volumes 'after the erase of the gaps' $x
    [void](Test-Write 'the erase of the disk with random data, two passes, a sample' 'erase' $null $x ([ordered]@{ what = 'disk'; method = 'random'; passes = 2; verify = 'sample' }))
    $c = Get-Certificate
    Test-That 'its certificate has two passes' ($c.result -eq 'complete' -and $c.passes -eq 2 -and $c.bytes_written -ge 2 * $x.size) (Get-Text $c)
    New-Disk $x @(, @{ at = 1; mb = 100; fs = 'exFAT'; label = 'Test' })
    [void](Test-Write 'the test of the disk' 'erase' $null $x ([ordered]@{ what = 'disk'; method = 'test'; passes = 1; verify = 'full' }))
    $c = Get-Certificate
    Test-That 'the test finds no bad place' ($c.result -eq 'complete' -and $c.bad_count -eq 0) (Get-Text $c)
    New-Disk $x @(, @{ at = 1; mb = 100; fs = 'exFAT'; label = 'Zeros' })
    [void](Test-Write 'the erase of the disk with zeros' 'erase' $null $x ([ordered]@{ what = 'disk'; method = 'zeros'; passes = 1; verify = 'full' }))
    $c = Get-Certificate
    Test-That 'its certificate is complete, disk' ($c.result -eq 'complete' -and $c.checked -and $c.bytes -eq $x.size) (Get-Text $c)
    Invoke-Detached $x { $script:n = [CqFile]::NotZero($x.file, 0, $x.size) }
    Test-That 'the file of the disk has only zeros' ($script:n -eq 0) "$script:n other bytes"
}

# A shadow copy of the drives with these letters. The answer has the number of the read and the paths.
function Open-Shadow([string[]]$letters) {
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'read'; op = 'shadow'; args = @{ volumes = @($letters | ForEach-Object { "${_}:" }) } })
    $paths = @{}
    while ($paths.Count -lt $letters.Count) {
        $e = Receive-Event $script:id 120
        if ($e.event -eq 'row') { $paths[[string]$e.volume[0]] = $e.path } elseif ($e.event -ne 'progress') { return @{ error = (Get-Text $e) } }
    }
    @{ id = $script:id; paths = $paths }
}
function Close-Shadow($w) {
    if ($w.error) { return }
    Send-Request ([ordered]@{ v = 1; id = $w.id; req = 'read_stop' })
    do { $e = Receive-Event $w.id 60 } while ($e.event -in 'row', 'progress')
    Test-That 'the shadow copy goes away' ($e.event -eq 'stopped') $e.event
}

function Test-Images($t) {
    $x, $y = $t
    New-Disk $x @(@{ at = 1; mb = 2000; fs = 'NTFS'; label = 'Main'; letter = 'auto' }, @{ at = 2001; mb = 300; fs = 'FAT32'; label = 'SMALL' })
    New-Disk $y @(, @{ at = 1; mb = 200; fs = 'exFAT'; label = 'Old' })
    $p = @(Get-Data $x)
    $files = New-Files (Get-Root $x $p[0]) 60
    $small = New-Files (Get-Root $x $p[1]) 20
    $image = "$Run\disk.cqimg"
    $numbers = @($p | ForEach-Object { [ordered]@{ number = [int]$_.PartitionNumber; start = [uint64]$_.Offset } })
    # a program holds a file open for writing: only a shadow copy can read the volume at one moment
    $open = [IO.File]::Open("$(Get-Root $x $p[0])data\sub\f0.bin", 'Open', 'ReadWrite', 'Read')
    try {
        $w = Open-Shadow @(Get-Letter $x $p[0])
        Test-That 'a shadow copy of the NTFS volume' (-not $w.error) $w.error
        $src = [ordered]@{ disk = (Get-DiskRef (Get-Target $x)); numbers = $numbers }
        if (-not $w.error) { $src.volumes = @(, [ordered]@{ number = [int]$p[0].PartitionNumber; path = @($w.paths.Values)[0] }) }
        $r = Invoke-Read 'image_make' $null $null ([ordered]@{ source = $src; target = [ordered]@{ path = $image; format = 'cqimg' }; mode = 'used'; check = $true }) 300
        Test-That 'an image of the disk with its check' ($r.event -eq 'done' -and $r.written -and $r.checked -and $r.bad -eq 0) (Get-Text $r)
        if ($r.event -eq 'done') {
            $src.disk = Get-DiskRef (Get-Target $x)
            $r = Invoke-Read 'image_compare' $null $null ([ordered]@{ image = @{ path = $image }; source = $src }) 300
            Test-That 'a compare of the image and the shadow copy answers' ($r.event -eq 'done') (Get-Text $r)
        }
        Close-Shadow $w
    } finally { $open.Dispose() }
    if (-not [IO.File]::Exists($image)) { return }
    $o = [ordered]@{ mode = 'used'; new_ids = $true; check = $true }
    if (Test-Write 'the restore to another disk' 'restore' @{ image = @{ path = $image } } $y @{ options = $o }) {
        $q = @(Get-Data $y)
        Test-That 'the disk has the partitions of the image' ($q.Count -eq 2 -and $q[0].Size -eq $p[0].Size -and $q[1].Size -eq $p[1].Size) "$($q.Count)"
        if ($q.Count -eq 2) {
            Test-Files 'the NTFS volume has the files' (Get-Root $y $q[0]) $files
            Test-Files 'the FAT32 volume has the files' (Get-Root $y $q[1]) $small
            Test-Volumes 'after the restore' $y
        }
    }
    Test-Files 'the source is correct' (Get-Root $x $p[0]) $files
    # without a shadow copy the helper locks the volume. One partition, in the format of Microsoft
    $src = [ordered]@{ disk = (Get-DiskRef (Get-Target $x)); parts = @([int]$p[1].PartitionNumber); numbers = $numbers }
    $r = Invoke-Read 'image_make' $null $null ([ordered]@{ source = $src; target = [ordered]@{ path = "$Run\part.vhdx"; format = 'vhdx' }; mode = 'used'; check = $true }) 300
    Test-That 'a VHDX image of one partition with a lock' ($r.event -eq 'done' -and $r.written) (Get-Text $r)
    $src = [ordered]@{ disk = (Get-DiskRef (Get-Target $x)); parts = @([int]$p[0].PartitionNumber); numbers = $numbers }
    $r = Invoke-Read 'image_make' $null $null ([ordered]@{ source = $src; target = [ordered]@{ path = "$Run\next.cqimg"; format = 'cqimg' }; mode = 'used'; check = $true; base = $image }) 300
    Test-That 'an incremental image, or a clear refusal' ($r.event -eq 'done' -or $r.code -ne 'protocol') (Get-Text $r)
    Remove-Item -LiteralPath $image, "$Run\part.vhdx", "$Run\next.cqimg" -Force -ErrorAction SilentlyContinue
}

function Test-Clones($t) {
    $x, $a, $b, $c = $t
    New-Disk $x @(@{ at = 1; mb = 300; fs = 'NTFS'; label = 'One' }, @{ at = 301; mb = 700; fs = 'NTFS'; label = 'Two' })
    foreach ($y in $a, $b, $c) { New-Disk $y @(, @{ at = 1; mb = 60; fs = 'exFAT'; label = 'Old' }) }
    $p = @(Get-Data $x)
    $one = New-Files (Get-Root $x $p[0]) 20
    $two = New-Files (Get-Root $x $p[1]) 60
    $o = [ordered]@{ mode = 'used'; new_ids = $true; check = $true }
    if (Test-Write 'a clone to two larger disks' 'clone' $x @($a, $b) ([ordered]@{ grow = [int]$p[1].PartitionNumber; options = $o })) {
        foreach ($y in $a, $b) {
            $q = @(Get-Data $y)
            $mb = [int]($y.size / $MiB)
            Test-That "$mb MB: two partitions, and the last one is larger" ($q.Count -eq 2 -and $q[1].Size -gt $p[1].Size) "$($q.Count) $($q[1].Size)"
            if ($q.Count -ne 2) { continue }
            Test-Files "$mb MB: the first partition has its files" (Get-Root $y $q[0]) $one
            Test-Files "$mb MB: the second partition has its files" (Get-Root $y $q[1]) $two
            $v = Get-Vol $q[1]
            Test-That "$mb MB: the file system uses the new space" ($DryRun -or $v.Size -gt $q[1].Size - 8 * $MiB) "$($v.Size) of $($q[1].Size)"
            Test-Volumes "$mb MB" $y
        }
    }
    Test-That 'each disk has its own GUID' (@(@($x, $a, $b) | ForEach-Object { (Get-DiskRef (Get-Target $_)).guid } | Sort-Object -Unique).Count -eq 3)
    $parts = @([ordered]@{ from = [int]$p[0].PartitionNumber; start = $MiB; length = 300 * $MiB }, [ordered]@{ from = [int]$p[1].PartitionNumber; start = 301 * $MiB; length = 500 * $MiB })
    if (Test-Write 'a clone to a smaller disk' 'clone' $x $c ([ordered]@{ parts = $parts; options = $o })) {
        $q = @(Get-Data $c)
        Test-That 'the partition is smaller' ($q.Count -eq 2 -and $q[1].Size -eq 500 * $MiB) "$($q.Count) $($q[1].Size)"
        if ($q.Count -eq 2) {
            Test-Files 'the smaller partition has its files' (Get-Root $c $q[1]) $two
            Test-Files 'the other partition has its files' (Get-Root $c $q[0]) $one
            Test-Volumes 'the smaller disk' $c
        }
    }
    Test-NoWrite 'a clone that does not fit is refused' (New-WritePlan 'clone' $x $c ([ordered]@{ parts = @(, [ordered]@{ from = [int]$p[1].PartitionNumber; start = $MiB; length = 1400 * $MiB }); options = $o }))
    [void](Test-Write 'an empty table for the next test' 'clear' $null $b @{ style = 'gpt' })
    if (Test-Write 'a clone of one partition' 'clone_part' $x $b ([ordered]@{ parts = @(, [ordered]@{ from = [int]$p[1].PartitionNumber; start = 100 * $MiB; length = [uint64]$p[1].Size }); options = $o })) {
        $q = Get-At $b (100 * $MiB)
        Test-That 'the partition is at its place' ($null -ne $q)
        if ($q) { Test-Files 'the partition has its files' (Get-Root $b $q) $two; Test-Volumes 'the clone of one partition' $b }
    }
    # with no change on both sides, the compare of a copy with the same IDs is equal
    if (Test-Write 'a clone of all sectors' 'clone' $x $a @{ options = [ordered]@{ mode = 'all'; new_ids = $true; check = $true } }) { Test-Files 'the copy of all sectors has the files' (Get-Root $a @(Get-Data $a)[1]) $two }
    Test-Files 'the source is correct after all clones' (Get-Root $x $p[1]) $two
    Test-Volumes 'the source' $x
}

function Test-MbrToGpt($t) {
    $x, $a, $b = $t
    if (-not (Test-Op 'prepare: an MBR disk' $x 'setup' $null ([ordered]@{ style = 'mbr'; fs = 'NTFS'; label = 'Mbr' }))) { return }
    foreach ($y in $a, $b) { New-Disk $y @(, @{ at = 1; mb = 60; fs = 'exFAT'; label = 'Old' }) }
    $p = @(Get-Data $x)
    $files = New-Files (Get-Root $x $p[0]) 40
    $o = [ordered]@{ mode = 'used'; new_ids = $true; check = $true }
    if (Test-Write 'a clone of an MBR disk' 'clone' $x $a @{ options = $o }) {
        Test-That 'the copy has an MBR' ((Get-Target $a).PartitionStyle -eq 'MBR')
        Test-Files 'the copy has the files' (Get-Root $a @(Get-Data $a)[0]) $files
        Test-Volumes 'the copy with an MBR' $a
    }
    $g = [ordered]@{ mode = 'used'; new_ids = $true; check = $true; style = 'gpt'; efi = 100 * $MiB }
    if (Test-Write 'a clone of an MBR disk as GPT with an EFI partition' 'clone' $x $b @{ options = $g }) {
        $q = @(Get-Parts $b)
        Test-That 'the copy has a GPT and an EFI partition' ((Get-Target $b).PartitionStyle -eq 'GPT' -and @($q | Where-Object { $_.Type -eq 'System' }).Count -eq 1) "$($q.Type -join ' ')"
        Test-Files 'the GPT copy has the files' (Get-Root $b @(Get-Data $b)[0]) $files
        Test-Volumes 'the copy with a GPT' $b
    }
    Test-Files 'the source is correct' (Get-Root $x $p[0]) $files
    Test-NoWrite 'an MBR disk without an identity is no target' (New-WritePlan 'clone' $b $x @{ options = $o }) 'identity'
}

function Test-Sectors($t) {
    $x, $y = $t
    Test-That 'the target has sectors of 4096 bytes' ((Get-Target $y).LogicalSectorSize -eq 4096)
    New-Disk $x @(@{ at = 1; mb = 300; fs = 'FAT32'; label = 'FILES' }, @{ at = 301; mb = 200; fs = 'NTFS'; label = 'Ntfs' })
    New-Disk $y @(, @{ at = 1; mb = 60; fs = 'exFAT'; label = 'Old' })
    $p = @(Get-Data $x)
    $files = New-Files (Get-Root $x $p[0]) 40
    [void](New-Files (Get-Root $x $p[1]) 5)
    $o = [ordered]@{ mode = 'used'; new_ids = $true; check = $true }
    Test-NoWrite 'NTFS of 512 bytes does not go to 4096 bytes' (New-WritePlan 'clone' $x $y @{ options = $o }) 'sector'
    if (Test-Write 'a FAT32 volume from 512 to 4096 bytes' 'clone' $x $y ([ordered]@{ parts = @(, [ordered]@{ from = [int]$p[0].PartitionNumber; start = $MiB; length = 300 * $MiB }); options = $o })) {
        $q = @(Get-Data $y)
        Test-That 'the partition is there' ($q.Count -eq 1)
        Test-Files 'the files are correct with the new sectors' (Get-Root $y $q[0]) $files
        Test-Volumes 'the disk with 4096 bytes' $y
    }
    [void](Test-Write 'a layout with FAT32 on 4096 bytes' 'layout' $null $y ([ordered]@{ style = 'gpt'; parts = @(, [ordered]@{ type = 'data'; name = 'Big'; fs = 'fat32'; label = 'BIG' }) }))
    $q = @(Get-Data $y)
    if ($q.Count -eq 1) { $files = New-Files (Get-Root $y $q[0]) 10; Test-Files 'it takes files' (Get-Root $y $q[0]) $files; Test-Volumes 'the FAT32 of 4096 bytes' $y }
}

# The operations of partmove. The layout: A, a gap of 200 MB, B. A split gives the new partition 1 GB or more.
function Test-Engine($t) {
    $x, $y = $t
    New-Disk $x @(@{ at = 1; mb = 2600; fs = 'NTFS'; label = 'A'; letter = 'auto' }, @{ at = 2801; mb = 700; fs = 'NTFS'; label = 'B'; letter = 'auto' })
    New-Disk $y @(, @{ at = 1; mb = 2000; fs = 'NTFS'; label = 'Stage'; letter = 'auto' })
    $p = @(Get-Data $x)
    $a = $p[0].Offset
    $files = New-Files (Get-Root $x $p[0]) 40
    $more = New-Files (Get-Root $x $p[0]) 30 'more'
    $b = New-Files (Get-Root $x $p[1]) 40
    $stage = "$(Get-Letter $y @(Get-Data $y)[0]):\Stage"
    [void][IO.Directory]::CreateDirectory("$(Get-Root $y @(Get-Data $y)[0])Stage")
    if (Test-Op 'move a partition to the left' $x 'move' $p[1] @{ offset = 2601 * $MiB }) {
        $q = Get-At $x (2601 * $MiB)
        Test-That 'the partition is at its new place' ($null -ne $q)
        if ($q) { Test-Files 'the moved partition has its files' (Get-Root $x $q) $b }
    }
    Test-Volumes 'after the move' $x
    if (Test-Op 'split a partition' $x 'split' (Get-At $x $a) ([ordered]@{ folders = @('more'); label = 'Split'; letter = 'none' })) {
        $q = @(Get-Data $x)
        $new = @($q | Where-Object { $_.Offset -gt $a } | Sort-Object Offset)[0]
        Test-That 'one more partition is there' ($q.Count -eq 3) "$($q.Count)"
        if ($q.Count -eq 3) {
            Test-Files 'the old partition has its files' (Get-Root $x (Get-At $x $a)) $files
            $r = Get-Root $x $new
            Test-Contents 'the new partition has the folder' $r $more (Get-Folders $r)
            Test-Volumes 'after the split' $x
            if (Test-Op 'merge the two partitions' $x 'merge' (Get-At $x $a) ([ordered]@{ from = [int]$new.PartitionNumber; from_start = [uint64]$new.Offset })) {
                $r = Get-Root $x (Get-At $x $a)
                Test-That 'two partitions are left' (@(Get-Data $x).Count -eq 2)
                Test-Files 'the files of the first partition are correct after the merge' $r $files
                Test-Contents 'the files of the second partition are there after the merge' $r $more (Get-Folders $r)
                Test-Volumes 'after the merge' $x
            }
        }
    }
    if (Test-Op 'another cluster size' $x 'cluster' (Get-At $x $a) ([ordered]@{ size = 16384; stage = $stage })) {
        $q = Get-At $x $a
        Test-That 'the clusters have 16384 bytes' ($DryRun -or (Get-Vol $q).AllocationUnitSize -eq 16384) "$((Get-Vol $q).AllocationUnitSize)"
        Test-Files 'the files are correct after the cluster change' (Get-Root $x $q) $files
        Test-Volumes 'after the cluster change' $x
    }
    $last = @(Get-Data $x | Sort-Object Offset)[-1]
    [void][IO.Directory]::CreateDirectory("$(Get-Root $y @(Get-Data $y)[0])Stage")      # the job before removed it
    if (Test-Op 'NTFS to FAT32' $x 'convert_fs' $last ([ordered]@{ fs = 'fat32'; stage = $stage; accept_loss = $true })) {
        $q = Get-At $x $last.Offset
        Test-That 'the partition has FAT32' ((Get-Vol $q).FileSystem -eq 'FAT32')
        Test-Files 'the files are correct on FAT32' (Get-Root $x $q) $b
        if (Test-Op 'FAT32 to NTFS' $x 'convert_fs' $q @{ fs = 'ntfs' }) {
            $q = Get-At $x $last.Offset
            Test-That 'the partition has NTFS' ((Get-Vol $q).FileSystem -eq 'NTFS')
            Test-Files 'the files are correct on NTFS' (Get-Root $x $q) $b
            Test-Volumes 'after the change to NTFS' $x
        }
    }
    [void](Test-Op 'a repair of a good file system' $x 'repair' (Get-At $x $a) $null)
    if (Test-Op 'GPT to MBR' $x 'convert' $null @{ style = 'mbr' }) {
        Test-That 'the disk has an MBR' ((Get-Target $x).PartitionStyle -eq 'MBR')
        $q = @(Get-Data $x)
        Test-Files 'the files are correct with the MBR' (Get-Root $x $q[0]) $files
        $r = New-Plan 'convert' (Get-DiskRef (Get-Target $x)) $null @{ style = 'gpt' }
        Test-That 'MBR to GPT without an identity is refused' ($r.event -eq 'error' -or -not $r.can_apply) (Get-Text $r)
    }
}

# Damage goes into the file of the detached disk. Then Windows and the writer see the damaged disk.
function Test-Repairs($t) {
    $x = $t[0]
    New-Disk $x @(@{ at = 1; mb = 120; fs = 'NTFS'; label = 'Ntfs' }, @{ at = 121; mb = 100; fs = 'FAT32'; label = 'FAT' })
    $p = @(Get-Data $x)
    $n = $p[0].Offset
    $f = $p[1].Offset
    $files = New-Files (Get-Root $x $p[0]) 20
    $fat = New-Files (Get-Root $x $p[1]) 20
    $zero = New-Object byte[] 512
    $same = { param($a, $b) [Convert]::ToBase64String($a) -eq [Convert]::ToBase64String($b) }

    $script:old = $null
    Invoke-Detached $x { $script:old = [CqFile]::Read($x.file, 512, 512); [CqFile]::Write($x.file, 512, $zero) }
    [void](Test-Read 'the table shows the damaged header' 'table' $x $null $null { param($r) $DryRun -or $r.main -ne 'ok' -and $r.copy -eq 'ok' })
    if (Test-Repair 'the repair of the GPT from its copy' $x ([ordered]@{ op = 'gpt_repair'; keep = $null; undo = "$Run\gpt.undo" })) {
        Test-That 'the old sectors are in a file' (Test-Path -LiteralPath "$Run\gpt.undo")
        [void](Test-Read 'the table is good' 'table' $x $null $null { param($r) $r.main -eq 'ok' -and $r.copy -eq 'ok' })
        Test-Files 'the files are correct after the repair of the table' (Get-Root $x $p[0]) $files
        if (Test-Repair 'the undo of the repair' $x ([ordered]@{ op = 'undo'; file = "$Run\gpt.undo" })) {
            Invoke-Detached $x { $script:now = [CqFile]::Read($x.file, 512, 512) }
            # Windows repairs the header itself when the disk comes back
            Test-That 'the damaged header is back, or Windows repaired it' ((& $same $script:now $zero) -or (& $same $script:now $script:old))
            [void](Test-Repair 'the repair again' $x ([ordered]@{ op = 'gpt_repair'; keep = 'backup'; undo = "$Run\gpt2.undo" }))
        }
        Invoke-Detached $x { $script:now = [CqFile]::Read($x.file, 512, 512) }
        Test-That 'the header has its old bytes' ($DryRun -or (& $same $script:now $script:old))
    } else { Invoke-Detached $x { [CqFile]::Write($x.file, 512, $script:old) } }      # the next tests need a good table

    Invoke-Detached $x { $script:old = [CqFile]::Read($x.file, $n, 512); [CqFile]::Write($x.file, $n, $zero) }
    [void](Test-Repair 'the repair of the boot sector of NTFS' $x ([ordered]@{ op = 'boot_repair'; number = [int]$p[0].PartitionNumber; start = [uint64]$n; from = 'backup'; undo = "$Run\boot.undo" }))
    Invoke-Detached $x { $script:now = [CqFile]::Read($x.file, $n, 512) }
    Test-That 'the boot sector has its old bytes' ($DryRun -or (& $same $script:now $script:old))
    Test-Files 'the files are correct after the repair of the boot sector' (Get-Root $x $p[0]) $files

    # the first record of the MFT. The mirror is the source of the repair.
    $script:mft = 0
    Invoke-Detached $x {
        $b = [CqFile]::Read($x.file, $n, 512)
        $script:mft = $n + [BitConverter]::ToInt64($b, 0x30) * $b[13] * [BitConverter]::ToUInt16($b, 11)
        if (-not $DryRun) { [CqFile]::Write($x.file, $script:mft, $zero) }
    }
    [void](Test-Repair 'the repair of the MFT from its mirror' $x ([ordered]@{ op = 'mft_mirror'; number = [int]$p[0].PartitionNumber; start = [uint64]$n; undo = "$Run\mft.undo" }))
    Invoke-Detached $x { $script:now = [CqFile]::Read($x.file, $script:mft, 512) }
    Test-That 'the MFT has its first record again' ($DryRun -or [Text.Encoding]::ASCII.GetString($script:now, 0, 4) -eq 'FILE')
    Test-Files 'the files are correct after the repair of the MFT' (Get-Root $x $p[0]) $files

    $script:at = 0
    Invoke-Detached $x {
        $b = [CqFile]::Read($x.file, $f, 512)
        # The second sector of the first FAT, after the reserved sectors. A mount of Windows writes the first sector of the first FAT to both FATs.
        $script:at = $f + (1 + [BitConverter]::ToUInt16($b, 14)) * [BitConverter]::ToUInt16($b, 11)
        $script:old = [CqFile]::Read($x.file, $script:at, 512)
        if (-not $DryRun) { [CqFile]::Write($x.file, $script:at, $zero) }
    }
    [void](Test-Repair 'the repair of the first FAT' $x ([ordered]@{ op = 'fat_repair'; number = [int]$p[1].PartitionNumber; start = [uint64]$f; undo = "$Run\fat.undo" }))
    Test-Files 'the files are correct after the repair of the FAT' (Get-Root $x $p[1]) $fat

    if (Test-Op 'delete a partition' $x 'delete' (Get-At $x $f) $null) {
        $r = Test-Read 'the search finds the lost partition' 'find_partitions' $x $null @{ deep = $false } { param($r) @($r.rows | Where-Object { $_.start -eq $f }).Count -ge 1 }
        $one = @($r.rows | Where-Object { $_.start -eq $f })[0]
        if ($one -and (Test-Repair 'the lost partition comes back into the table' $x ([ordered]@{ op = 'table_add'; start = [uint64]$one.start; length = [uint64]$one.length; undo = "$Run\add.undo" }))) {
            $q = Get-At $x $f
            Test-That 'the partition is there' ($null -ne $q)
            if ($q) { Test-Files 'it has its files' (Get-Root $x $q) $fat }
        }
    }
    Test-Volumes 'after the repairs' $x
}

# An MBR disk: the writer works alone, because the helper refuses this disk.
function Test-Mbr($t) {
    $x = $t[0]
    if (-not (Test-Op 'prepare: an MBR disk' $x 'setup' $null ([ordered]@{ style = 'mbr'; fs = 'exFAT'; label = 'Mbr' }))) { return }
    Test-NoWrite 'the helper refuses an MBR disk without an identity' (New-WritePlan 'clear' $null $x @{ style = 'mbr' }) 'identity'
    if (-not (Test-Direct 'a new MBR layout' $x ([ordered]@{ op = 'layout'; style = 'mbr'; parts = @([ordered]@{ size = 100 * $MiB; type = 'data'; fs = 'fat32'; label = 'ONE' }, [ordered]@{ size = 40 * $MiB; type = 'data'; fs = 'fat32'; label = 'GAP' }, [ordered]@{ size = 100 * $MiB; type = 'data'; fs = 'fat32'; label = 'TWO' }, [ordered]@{ size = 100 * $MiB; type = 'data'; fs = 'fat32'; label = 'THREE' }) }))) { return }
    # a logical partition needs a free sector before it, and a layout has no gaps
    # The helper refuses `delete` here (no identity), so the second entry of the table goes away in the file.
    Invoke-Detached $x { [CqFile]::Write($x.file, 446 + 16, (New-Object byte[] 16)) }
    if ($DryRun) { $d = Get-Target $x; Set-DryParts $d @($d.parts | Where-Object { $_.PartitionNumber -ne 2 }) }
    $p = @(Get-Data $x)
    Test-That 'three partitions in an MBR' ((Get-Target $x).PartitionStyle -eq 'MBR' -and $p.Count -eq 3) "$($p.Count)"
    if ($p.Count -ne 3) { return }
    $files = @{}
    foreach ($q in $p) { $files["$($q.Offset)"] = New-Files (Get-Root $x $q) 12 }
    $check = { param($when) foreach ($q in $p) { $now = Get-At $x $q.Offset; if ($now) { Test-Files "$when, the partition at $($q.Offset / $MiB) MB has its files" (Get-Root $x $now) $files["$($q.Offset)"] } else { Test-That "$when, the partition at $($q.Offset / $MiB) MB is there" $false } } }
    $two = [ordered]@{ number = [int]$p[1].PartitionNumber; start = [uint64]$p[1].Offset }
    if (Test-Direct 'a primary partition becomes a logical one' $x ([ordered]@{ op = 'logical'; number = $two.number; start = $two.start; to = 'logical' })) {
        & $check 'logical'
        [void](Test-Read 'the table has an extended partition' 'table' $x $null $null { param($r) $r.style -eq 'mbr' })
        $now = Get-At $x $two.start
        if ($now -and (Test-Direct 'the logical partition becomes a primary one' $x ([ordered]@{ op = 'logical'; number = [int]$now.PartitionNumber; start = $two.start; to = 'primary' }))) { & $check 'primary' }
    }
    if (Test-Direct 'the first partition becomes active' $x ([ordered]@{ op = 'edit'; edits = @(, [ordered]@{ number = 1; start = [uint64]$p[0].Offset; active = $true }) })) { Test-That 'Windows shows it as active' ([bool](Get-At $x $p[0].Offset).IsActive) }
    if (Test-Direct 'a new start code' $x ([ordered]@{ op = 'mbr_code'; undo = "$Run\code.undo" })) {
        & $check 'start code'
        [void](Test-Direct 'the undo of the start code' $x ([ordered]@{ op = 'undo'; file = "$Run\code.undo" }))
        & $check 'undo'
    }
    $e = Invoke-Direct $x ([ordered]@{ op = 'layout'; style = 'mbr'; parts = @(1..5 | ForEach-Object { [ordered]@{ size = 9000 * $MiB; type = 'data' } }) })
    Test-That 'a layout that does not fit is refused' ($e.event -ne 'done') (Get-Text $e)
    [void](Test-Direct 'clear: no table' $x ([ordered]@{ op = 'clear'; style = 'none' }))
}

# The requests of the recovery have the partition in args.
function Test-Recovery($t) {
    $x = $t[0]
    New-Disk $x @(@{ at = 1; mb = 200; fs = 'NTFS'; label = 'Ntfs' }, @{ at = 201; mb = 200; fs = 'exFAT'; label = 'Exfat' })
    $k = 0
    $gone = @{}
    foreach ($q in @(Get-Data $x)) {
        $root = Get-Root $x $q
        $files = New-Files $root 30
        $list = @{}
        foreach ($name in @($files.Keys | Sort-Object | Select-Object -First 4)) { $list[$name] = $files[$name] }
        $gone["$($q.Offset)"] = $list
    }
    Set-Attached $x $false; Set-Attached $x $true                # all is on the disk before the delete
    foreach ($q in @(Get-Data $x)) { foreach ($name in $gone["$($q.Offset)"].Keys) { [IO.File]::Delete("$(Get-Root $x $q)$name") } }
    Set-Attached $x $false; Set-Attached $x $true
    foreach ($q in @(Get-Data $x)) {
        $k++
        $list = $gone["$($q.Offset)"]
        $fs = (Get-Vol $q).FileSystem
        $r = Test-Read "${fs}: the search finds deleted files" 'find_files' $x $null ([ordered]@{ part = (Get-ReadPart $q); how = 'deleted' }) { param($r) $r.count -ge $list.Count }
        if ($r.trim) { Add-Note "$fs recovery" 'Windows cleared the space of the deleted files (TRIM).' }
        $all = @($r.rows | ForEach-Object { $_.files })
        $mine = @(foreach ($name in $list.Keys) { $leaf = [IO.Path]::GetFileName($name); @($all | Where-Object { $_.name -eq $leaf -and $_.size -gt 0 })[0] }) | Where-Object { $_ }
        Test-That "${fs}: the deleted files have their names" (@($mine).Count -eq $list.Count) "$(@($all | ForEach-Object { "$($_.path)/$($_.name) $($_.state)" }) -join ', ')"
        if (-not @($mine).Count) { continue }
        [void][IO.Directory]::CreateDirectory("$Run\found$k")
        [void](Test-Read "${fs}: the copies of the deleted files" 'recover_files' $x $null ([ordered]@{ part = (Get-ReadPart $q); items = @($mine | ForEach-Object { [string]$_.id }); to = "$Run\found$k"; keep_folders = $true; hashes = $false }) { param($r) $r.files -ge 1 -and $r.bad -eq 0 })
        $have = @{}
        foreach ($f in [IO.Directory]::GetFiles("$Run\found$k", '*', 'AllDirectories')) { $have[[CqFile]::Hash($f)] = 1 }
        $bad = @($list.Keys | Where-Object { -not $have[$list[$_]] })
        Test-That "${fs}: the copies have the old bytes" ($bad.Count -eq 0) $(if ($bad.Count) { "different: $($bad -join ', ')" } else { "$($list.Count) files" })
        $r = Invoke-Read 'recover_files' (Get-DiskRef (Get-Target $x)) $null ([ordered]@{ part = (Get-ReadPart $q); items = @([string]@($mine)[0].id); to = (Get-Root $x $q); keep_folders = $false; hashes = $false })
        Test-That "${fs}: a copy to the same disk is refused" ($r.event -eq 'error') $r.code
    }
}

function Test-Care($t) {
    $x = $t[0]
    New-Disk $x @(, @{ at = 1; mb = 600; fs = 'NTFS'; label = 'Care'; letter = 'auto' })
    $p = @(Get-Data $x)[0]
    $files = New-Files (Get-Root $x $p) 30
    $r = Invoke-Care $x $p @{ do = 'trim' }
    Test-That 'TRIM of the drive' ($r.event -eq 'done' -or $r.code -eq 'unsupported') (Get-Text $r)
    $r = Invoke-Care $x $p @{ do = 'defrag' }
    Test-That 'defragmentation of a virtual disk is refused' (Test-Code $r 'check') (Get-Text $r)
    $r = Invoke-Care $x $p ([ordered]@{ do = 'devdrive'; label = 'Dev' })
    Test-That 'a Dev Drive on a small partition is refused' ($r.event -eq 'error' -and $r.code -ne 'protocol') (Get-Text $r)
    $r = Invoke-Care $x $null @{ do = 'cache' }
    Test-That 'the write cache answers, or is not there' ($r.event -eq 'done' -or $r.code -in 'unsupported', 'io') (Get-Text $r)
    $mount = "$Run\mount"
    [void][IO.Directory]::CreateDirectory($mount)
    $r = Invoke-Care $x $p ([ordered]@{ do = 'folder'; folder = $mount; on = $true })
    Test-That 'the drive is in a folder' ($r.event -eq 'done') (Get-Text $r)
    if ($r.event -eq 'done') {
        if (-not $DryRun) { Test-Files 'the folder shows the files' "$mount\" $files }
        $r = Invoke-Care $x (Get-At $x $p.Offset) ([ordered]@{ do = 'folder'; folder = $mount; on = $false })
        Test-That 'the drive leaves the folder' ($r.event -eq 'done' -and @([IO.Directory]::GetFileSystemEntries($mount)).Count -eq 0) (Get-Text $r)
    }
    foreach ($q in @('read_only', 'IsReadOnly'), @('offline', 'IsOffline')) {
        $r = Invoke-Care $x $null ([ordered]@{ do = 'state'; $q[0] = $true })
        Test-That "$($q[0]): on" ($r.event -eq 'done' -and (Get-Target $x).($q[1])) (Get-Text $r)
        if ($q[0] -eq 'read_only') { Test-NoWrite 'a read-only disk is no target' (New-WritePlan 'clear' $null $x @{ style = 'gpt' }) }
        $r = Invoke-Care $x $null ([ordered]@{ do = 'state'; $q[0] = $false })
        Test-That "$($q[0]): off" ($r.event -eq 'done' -and -not (Get-Target $x).($q[1])) (Get-Text $r)
    }
    Test-Files 'the files are correct after all' (Get-Root $x $p) $files
    Test-Volumes 'after all' $x
}

# The copy engine works with normal rights in the app. Here it gets only folders of the virtual disk: it never gets a path of another drive.
function Test-Wipe($t) {
    $x = $t[0]
    New-Disk $x @(, @{ at = 1; mb = 300; fs = 'NTFS'; label = 'Wipe'; letter = 'auto' })
    $p = @(Get-Data $x)[0]
    $files = New-Files (Get-Root $x $p) 20
    $mark = [guid]::NewGuid().ToByteArray()
    $free = [guid]::NewGuid().ToByteArray()
    $root = "$(Get-Letter $x $p):\"
    [CqFile]::Marked("$(Get-Root $x $p)secret.dat", $mark, 8192)
    [CqFile]::Marked("$(Get-Root $x $p)old.dat", $free, 8192)
    Set-Attached $x $false
    $script:n = if ($DryRun) { 8192 } else { [CqFile]::Marks($x.file, $mark) }
    Set-Attached $x $true
    Test-That 'the content of the file is on the disk' ($script:n -ge 8192) "$script:n sectors"
    $root = "$(Get-Letter $x $p):\"
    [IO.File]::Delete("$(Get-Root $x $p)old.dat")
    [void][IO.Directory]::CreateDirectory("$Run\jobs")
    $ask = {
        param($lines)
        if ((Get-Letter $x $p) -ne $root[0]) { throw 'The letter is of another partition.' }
        Invoke-Copy $lines
    }
    $v = [ordered]@{ paths = @("${root}secret.dat"); method = 'random'; passes = 1; links = 'skip'; delete_anyway = $false }
    $r = & $ask ([ordered]@{ v = 1; id = 1; req = 'read'; op = 'wipe_plan'; args = $v })
    Test-That 'the plan of the erase of a file' ($r.event -eq 'done' -and $r.can_run -and $r.files -eq 1) (Get-Text $r)
    if ($r.event -eq 'done' -and $r.can_run) {
        $v.plan = $r.plan
        $r = & $ask ([ordered]@{ v = 1; id = 2; req = 'read'; op = 'wipe_files'; args = $v })
        Test-That 'the erase of a file' ($r.event -eq 'done' -and $r.result -eq 'complete' -and -not [IO.File]::Exists("$(Get-Root $x $p)secret.dat")) (Get-Text $r)
    }
    $r = & $ask ([ordered]@{ v = 1; id = 3; req = 'read'; op = 'wipe_free'; args = [ordered]@{ root = $root; method = 'random'; limit = 400 * $MiB } })
    Test-That 'the erase of the free space' ($r.event -eq 'done' -and $r.removed) (Get-Text $r)
    $script:m = 0
    Invoke-Detached $x { if ($DryRun) { $script:n = 0 } else { $script:n = [CqFile]::Marks($x.file, $mark); $script:m = [CqFile]::Marks($x.file, $free) } }
    Test-That 'the content of the erased file is not on the disk' ($script:n -eq 0) "$script:n sectors"
    Test-That 'the content of the deleted file is not on the disk' ($script:m -eq 0) "$script:m sectors"
    Test-Files 'the other files are correct' (Get-Root $x $p) $files
    Test-Volumes 'after the erase of the free space' $x
}
function Invoke-Copy($o) {
    $line = ConvertTo-Json $o -Compress -Depth 8
    Write-Line "copy> $line"
    if ($DryRun) { Save-DryRequest 'copy' $line; return Get-DryRead (ConvertFrom-Json $line) }
    $i = New-Object Diagnostics.ProcessStartInfo (Join-Path $Bin 'ConquerorDisk.exe'), "copy --jobs `"$Run\jobs`""
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardOutput = $true; $i.RedirectStandardInput = $true
    $p = [Diagnostics.Process]::Start($i)
    $b = $utf8.GetBytes($line + "`n")
    $p.StandardInput.BaseStream.Write($b, 0, $b.Length); $p.StandardInput.BaseStream.Flush()
    $last = $null
    $until = (Get-Date).AddMinutes(3)
    while ((Get-Date) -lt $until) {
        $get = $p.StandardOutput.ReadLineAsync()
        if (-not $get.Wait(60000)) { break }
        if ($null -eq $get.Result) { break }
        $e = ConvertFrom-Json $get.Result
        if ($e.event -ne 'progress') { Write-Line "copy< $($get.Result)" }
        if ($e.event -in 'done', 'error', 'stopped') { $last = $e; break }
    }
    $p.StandardInput.Close()
    if (-not $p.WaitForExit(30000)) { $p.Kill() }
    if (-not $last) { throw 'The copy engine gave no end.' }
    $last
}

function Test-BigFat($t) {
    $x = $t[0]
    New-Disk $x @()
    if (-not (Test-Write 'one FAT32 partition on 200 GB' 'layout' $null $x ([ordered]@{ style = 'gpt'; parts = @(, [ordered]@{ type = 'data'; name = 'Big'; fs = 'fat32'; label = 'BIG' }) }))) { return }
    $p = @(Get-Data $x)[0]
    $v = Get-Vol $p
    Test-That 'Windows shows FAT32 with the full size' ($v.FileSystem -eq 'FAT32' -and ($DryRun -or $v.Size -gt 199GB)) "$($v.FileSystem) $($v.Size)"
    $files = New-Files (Get-Root $x $p) 30
    Set-Attached $x $false; Set-Attached $x $true
    Test-Files 'the files are correct after a new attach' (Get-Root $x $p) $files
    [void](Test-Write 'a format of the same partition' 'format_fat32' $null $x ([ordered]@{ number = [int]$p.PartitionNumber; start = [uint64]$p.Offset; label = 'SECOND'; full = $false }))
    Test-That 'the volume has its new name' ((Get-Vol (Get-At $x ([uint64]$p.Offset))).FileSystemLabel -eq 'SECOND')   # $p is from before the new attach
    Test-Volumes 'the large FAT32' $x
    Write-Line "the VHDX has $((Get-Item -LiteralPath $x.file).Length) bytes"
}

function Test-BitLocker($t) {
    $x = $t[0]
    New-Disk $x @(, @{ at = 1; mb = 700; fs = 'NTFS'; label = 'Locked'; letter = 'auto' })
    $p = @(Get-Data $x)[0]
    $files = New-Files (Get-Root $x $p) 20
    $b = [byte[]](1..18); (New-Object Security.Cryptography.RNGCryptoServiceProvider).GetBytes($b)
    $word = 'Aa1!' + [Convert]::ToBase64String($b)
    $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'read' })
    if (Test-Code $r 'unsupported') { Add-Note 'BitLocker' 'This Windows has no BitLocker for this drive.'; return }
    Test-That 'BitLocker is off' ($r.event -eq 'done' -and $r.state -eq 'off') (Get-Text $r)
    $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'prepare' })
    if ($r.event -eq 'error' -and $r.code -in 'unsupported', 'denied') { Add-Note 'BitLocker' "Windows does not permit it: $($r.message)"; return }
    $key = @($r.keys | Where-Object { $_.key })[0]
    Test-That 'a recovery key, before all else' ($r.event -eq 'done' -and $key) (Get-Text $r)
    if (-not $key) { return }
    $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'encrypt'; id = $key.id; secret = $word; full = $false })
    Test-That 'the encryption starts' ($r.event -eq 'done') (Get-Text $r)
    if ($r.event -ne 'done') { return }
    $wait = { param($state) foreach ($i in 1..120) { $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'read' }); if ($r.event -ne 'done' -or $r.state -eq $state) { break }; Start-Sleep 1 }; $r }
    $r = & $wait 'on'
    Test-That 'the drive is encrypted' ($r.state -eq 'on') (Get-Text $r)
    Test-Files 'the files are correct on the encrypted drive' (Get-Root $x $p) $files
    $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'lock' })
    Test-That 'the drive is locked' ($r.event -eq 'done') (Get-Text $r)
    if ($r.event -eq 'done') {
        $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'unlock'; secret = 'Wrong-password-1' })
        Test-That 'a wrong password does not open it' (Test-Code $r 'password') (Get-Text $r)
        [void](Test-Read 'identify finds BitLocker' 'identify' $x $null $null { param($r) @($r.rows | Where-Object { $_.kind -eq 'bitlocker' }).Count -eq 1 })
        $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'unlock'; secret = $word })
        Test-That 'the password opens it' ($r.event -eq 'done') (Get-Text $r)
        if ($r.event -ne 'done') { $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'unlock'; secret = $key.key }); Test-That 'the recovery key opens it' ($r.event -eq 'done') (Get-Text $r) }
        Test-Files 'the files are correct after the unlock' (Get-Root $x $p) $files
    }
    $r = Invoke-Care $x $p ([ordered]@{ do = 'bitlocker'; step = 'decrypt' })
    Test-That 'the decryption starts' ($r.event -eq 'done') (Get-Text $r)
    $r = & $wait 'off'
    Test-That 'BitLocker is off again' ($r.state -eq 'off') (Get-Text $r)
    Test-Files 'the files are correct at the end' (Get-Root $x $p) $files
}

# The operation `to_basic`. A build without it answers `protocol`, and the case is only a note.
function Test-Dynamic($t) {
    $x = $t[0]
    New-Disk $x @(, @{ at = 1; mb = 400; fs = 'NTFS'; label = 'Basic' })
    $probe = New-WritePlan 'to_basic' $null $x ([ordered]@{ style = 'gpt'; undo = "$Run\dynamic.undo" })
    if (Test-Code $probe 'protocol') { Add-Note 'a dynamic disk becomes a basic one' "This build does not have the operation: $($probe.message)"; return }
    Test-NoWrite 'a basic disk is refused' $probe
    $files = New-Files (Get-Root $x @(Get-Data $x)[0]) 30
    # with "attach vdisk", diskpart selects this disk itself. Without a selected disk it refuses the change.
    Set-Attached $x $false
    try { if ($DryRun) { Set-DryAttached $x $true } else { Invoke-Diskpart @("select vdisk file=`"$($x.file)`"", 'attach vdisk', 'convert dynamic') } } catch { Add-Note 'a dynamic disk' "Windows did not make one: $_"; if (-not @(Get-Disk | Where-Object { $_.Location -eq $x.file }).Count) { Set-Attached $x $true }; return }
    if (-not $DryRun) { Start-Sleep 3 }
    [void](Test-Read 'the table shows a dynamic disk' 'table' $x $null $null { param($r) $DryRun -or @($r.rows | Where-Object { "$($_.type_name)" -like '*dynamic*' }).Count -ge 1 })
    # the writer wants the disk offline, as in Disk Management
    Set-Disk -Path (Get-Target $x).Path -IsOffline $true -ErrorAction Stop
    $v = [ordered]@{ style = 'gpt'; undo = "$Run\dynamic2.undo" }
    foreach ($style in 'other', 'gpt') {                         # the helper calls the table of a dynamic disk "other"
        $ref = Get-DiskRef (Get-Target $x)
        $ref.style = $style
        $w = New-WritePlan 'to_basic' $null $null $v $null $ref
        if ($w.event -eq 'done') { break }
    }
    Test-That 'the plan for the dynamic disk' ($w.event -eq 'done' -and $w.can_apply) (Get-Text $w)
    if ($w.event -ne 'done' -or -not $w.can_apply) { return }
    [void](Get-Target $x)
    $e = Invoke-Read 'write_apply' $null $null ([ordered]@{ write = [int]$w.write }) 300
    Test-That 'the dynamic disk becomes a basic one' ($e.event -eq 'done') (Get-Text $e)
    if ($e.event -eq 'done') {
        Set-Attached $x $false; Set-Attached $x $true            # the driver of dynamic disks forgets the disk
        if ((Get-Target $x).IsOffline) { Set-Disk -Path (Get-Target $x).Path -IsOffline $false -ErrorAction Stop }
        $q = @(Get-Data $x)
        Test-That 'one basic partition is there' ($q.Count -eq 1 -and $q[0].Type -eq 'Basic') "$($q.Count) $($q.Type)"
        if ($q.Count -eq 1) { Test-Files 'the files are correct on the basic disk' (Get-Root $x $q[0]) $files; Test-Volumes 'the basic disk' $x }
    }
}

# Storage Spaces: the request `pool`. A build without it answers with an error, and the case is only a note.
function Invoke-Pool($values) { Invoke-Read 'pool' $null $null $values 180 }
function Invoke-PoolStep([string]$what, $values) {
    $values.step = 'plan'
    $r = Invoke-Pool $values
    if ($r.event -eq 'done') { $values.step = 'apply'; $values.plan = $r.plan; $r = Invoke-Pool $values }
    Test-That $what ($r.event -eq 'done') (Get-Text $r)
    $r.event -eq 'done'
}
function Test-Pool($t) {
    $r = Invoke-Pool @{ do = 'list' }
    if ($r.event -ne 'done') { Add-Note 'Storage Spaces' "This build does not have the request: $($r.code)"; return }
    $name = "ConquerorTest$([guid]::NewGuid().ToString('N').Substring(0, 8))"
    $ids = @()
    foreach ($x in $t) {
        $n = (Get-Target $x).Number
        $d = @($r.free | Where-Object { $_.number -eq $n -and $_.size -eq $x.size })
        if ($d.Count -ne 1) { Add-Note 'Storage Spaces' "Windows does not offer the virtual disk $n for a pool."; return }
        $ids += [string]$d[0].id
    }
    $own = { $l = Invoke-Pool @{ do = 'list' }; $q = @($l.pools | Where-Object { $_.name -eq $name }); if ($q.Count -ne 1 -or @($q[0].disks | Where-Object { $ids -notcontains $_.id }).Count) { throw 'The pool of this run is not there exactly one time.' }; $q[0] }
    [IO.File]::WriteAllText("$Run\pool.name", $name)            # before the change, for the clean-up
    if (-not (Invoke-PoolStep 'a new pool of three disks' ([ordered]@{ do = 'new_pool'; name = $name; disks = $ids }))) { return }
    $q = & $own
    Test-That 'the pool has our three disks' (@($q.disks).Count -eq 3)
    if (Invoke-PoolStep 'a space with a mirror' ([ordered]@{ do = 'new_space'; pool = $q.id; name = 'Mirror'; layout = 'mirror'; size = 1024 * $MiB })) {
        $q = & $own
        $s = @($q.spaces)[0]
        Test-That 'the space is healthy' (@($q.spaces).Count -eq 1 -and $s.health -eq 0 -and $s.layout -eq 'Mirror') (Get-Text $s)
        [void](Invoke-PoolStep 'the space goes away' ([ordered]@{ do = 'delete_space'; pool = $q.id; space = $s.id }))
    }
    $q = & $own
    if (Invoke-PoolStep 'the pool goes away' ([ordered]@{ do = 'delete_pool'; pool = $q.id })) {
        Remove-Item -LiteralPath "$Run\pool.name"
        $l = Invoke-Pool @{ do = 'list' }
        Test-That 'no pool of this run is left' (@($l.pools | Where-Object { $_.name -eq $name }).Count -eq 0)
    }
}
# A pool that a failed case left: only the one with the name of this run, and only when all its disks are files of this run.
function Remove-Pool {
    if ($DryRun -or -not (Test-Path -LiteralPath "$Run\pool.name")) { return }
    $name = [IO.File]::ReadAllText("$Run\pool.name")
    $pool = @(Get-StoragePool -FriendlyName $name -ErrorAction SilentlyContinue)
    if (-not $pool.Count) { Remove-Item -LiteralPath "$Run\pool.name"; return }
    $disks = @(Get-PhysicalDisk -StoragePool $pool[0] -ErrorAction Stop)
    if ($pool.Count -ne 1 -or $name -notlike 'ConquerorTest*' -or $pool[0].IsPrimordial -or $disks.Count -ne 3 -or @($disks | Where-Object { $_.BusType -ne 'File Backed Virtual' }).Count) { throw "The pool $name isn't only of virtual disks." }
    Get-VirtualDisk -StoragePool $pool[0] -ErrorAction SilentlyContinue | Remove-VirtualDisk -Confirm:$false -ErrorAction SilentlyContinue
    Remove-StoragePool -InputObject $pool[0] -Confirm:$false -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath "$Run\pool.name"
}

if ($DryRun) { . (Join-Path $PSScriptRoot '..\tests\disk_suite_false.ps1') }

# ---- one case -----------------------------------------------------------------------------------------------------------------------

if ($Worker) {
    $script:caseName = $Worker
    $script:logFile = "$Run\$Worker.log"
    $t = @(for ($i = 0; $i -lt @($plan[$Worker]).Count; $i++) { New-SuiteDisk $Worker $i })
    try {
        foreach ($x in $t) { New-DiskFile $x; Set-Attached $x $true; [void](Get-Target $x) }
        $r = Open-Session
        [IO.File]::WriteAllText("$Run\$Worker.pid", "$($script:s.HelperId)")
        Test-That 'the session starts with the engines' ($r.ops -contains 'move' -and $r.ops -contains 'clone') "$($r.engine)"
        switch ($Worker) {
            'system' { Test-SystemPlans $t }  'read' { Test-Reads $t }  'layout' { Test-Layouts $t }  'erase' { Test-Erase $t }  'image' { Test-Images $t }  'clone' { Test-Clones $t }
            'mbrgpt' { Test-MbrToGpt $t }  'repair' { Test-Repairs $t }  'engine' { Test-Engine $t }  'mbr' { Test-Mbr $t }  'recover' { Test-Recovery $t }  'care' { Test-Care $t }
            'sector' { Test-Sectors $t }  'wipe' { Test-Wipe $t }  'fat32big' { Test-BigFat $t }  'bitlocker' { Test-BitLocker $t }  'dynamic' { Test-Dynamic $t }  'pool' { Test-Pool $t }
        }
    } catch { Test-That 'the case ran to its end' $false "$_ $($_.ScriptStackTrace)" }
    finally {
        $script:plansOnly = $false
        try { Save-Results "$Run\$Worker.json" } catch { }       # what is there, before a step that can take long
        try { Close-Session } catch { Test-That 'the session closes' $false "$_" }
        try { Remove-Pool } catch { Test-That 'the pool goes away' $false "$_" }
        foreach ($x in $t) { try { if (Test-Attached $x.file) { Set-Attached $x $false } } catch { Test-That "detach $($x.file)" $false "$_" } }
        Save-Results "$Run\$Worker.json"
    }
    exit 0
}

# ---- the run -----------------------------------------------------------------------------------------------------------------------

function Complete-Run([int]$code) {
    Save-Results $Out
    $bad = @($script:results | Where-Object { $_.ok -eq $false }).Count
    "{0} checks, {1} failed, {2} notes. {3}" -f @($script:results | Where-Object { $null -ne $_.ok }).Count, $bad, @($script:results | Where-Object { $null -eq $_.ok }).Count, $Out
    exit $(if ($code) { $code } elseif ($bad) { 1 } else { 0 })
}
function Stop-Run([string]$why) { Test-That 'the test can run' $false $why; Complete-Run 2 }
# The helper of a stopped case ends at a safe place, because its pipe is gone. After a minute only this helper is stopped, by its number.
function Wait-Helper([string]$case) {
    if (-not (Test-Path -LiteralPath "$Run\$case.pid")) { return }
    $p = Get-Process -Id ([int][IO.File]::ReadAllText("$Run\$case.pid")) -ErrorAction SilentlyContinue
    if ($p -and $p.Name -eq 'ConquerorAdmin' -and -not $p.WaitForExit(60000)) { Test-That 'the helper ends after a stop' $false; $p.Kill() }
    foreach ($i in 1..30) { if (-not @(Get-Process ConquerorDisk, ConquerorDiskWrite, partmove, ssdclone -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Bin, [StringComparison]::OrdinalIgnoreCase) }).Count) { break }; Start-Sleep 1 }
}
# The files of the plan that are a disk now
function Get-OwnDisks {
    foreach ($c in $plan.Keys) { for ($i = 0; $i -lt @($plan[$c]).Count; $i++) { $x = New-SuiteDisk $c $i; if ((Test-Path -LiteralPath $x.file) -and (Test-Attached $x.file)) { $x } } }
}

foreach ($f in $Out, $Log) { [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($f)) }
[IO.File]::WriteAllText($Log, '', $utf8)
foreach ($f in 'ConquerorAdmin.exe', 'ConquerorDisk.exe', 'ConquerorDiskWrite.exe', 'partmove.exe', 'ssdclone.exe') { if (-not (Test-Path -LiteralPath "$Bin\$f")) { Stop-Run "$f isn't in $Bin." } }
$me = New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())
$admin = $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $DryRun -and -not $admin) { Stop-Run 'Start this script as an administrator.' }
$temp = [IO.Path]::GetFullPath($env:TEMP)
if (((New-Object IO.DriveInfo $temp.Substring(0, 1)).AvailableFreeSpace) -lt 15GB) { Stop-Run 'The drive of %TEMP% has less than 15 GB free.' }
if (-not $DryRun -and (Read-Journal)) { Stop-Run 'An interrupted job of the user is on this PC. Continue it first.' }
$Run = (New-Item -ItemType Directory -Path (Join-Path $temp ('Conqueror-suite-' + [guid]::NewGuid().ToString('N').Substring(0, 12)))).FullName
$hadJournal = $false
$cases = @($plan.Keys | Where-Object { $_ -match "^(?:$Only)$" -or $Only -eq '.' })
$until = (Get-Date).AddMinutes($Minutes)
$p = $null
if ($DryRun) { [IO.File]::WriteAllText("$Out.requests", '', $utf8) }
try {
    foreach ($c in $cases) {
        $script:caseName = $c
        $left = [Math]::Min($limit * 60000, ($until - (Get-Date)).TotalMilliseconds)
        if ($left -lt 45000) { Test-That 'the case ran' $false 'The time of the run is over.'; Save-Results $Out; continue }
        if (((New-Object IO.DriveInfo $Run.Substring(0, 1)).AvailableFreeSpace) -lt 5GB) { Test-That 'the case ran' $false 'The drive has less than 5 GB free.'; Save-Results $Out; continue }
        $clock = [Diagnostics.Stopwatch]::StartNew()
        try {
            $i = New-Object Diagnostics.ProcessStartInfo "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"
            $i.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Bin `"$Bin`" -Out `"$Out`" -Worker $c -Run `"$Run`" -Minutes $Minutes$(if ($DryRun) { ' -DryRun' })"
            $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardError = $true; $i.RedirectStandardOutput = $true
            $p = [Diagnostics.Process]::Start($i)
            $err = $p.StandardError.ReadToEndAsync()
            $text = $p.StandardOutput.ReadToEndAsync()
            $ended = $p.WaitForExit([int]$left)
            if (-not $ended) { $p.Kill(); $p.WaitForExit() }     # only our own PowerShell
            if (Test-Path -LiteralPath "$Run\$c.json") { foreach ($r in @(Get-Content -LiteralPath "$Run\$c.json" -Raw -Encoding UTF8 | ConvertFrom-Json)) { foreach ($x in @($r)) { [void]$script:results.Add($x) } } }
            elseif ($ended) { Test-That 'the case gives a result' $false "$(if ($err.Wait(5000)) { $err.Result }) $(if ($text.Wait(5000)) { $text.Result })" }
            if (-not $ended) {
                Test-That 'the case ends in time' $false "$([int]$clock.Elapsed.TotalSeconds) s"
                if (-not (Test-Path -LiteralPath "$Run\$c.json") -and (Test-Path -LiteralPath "$Run\$c.log")) {      # the checks before the stop are in the log
                    foreach ($l in [IO.File]::ReadAllLines("$Run\$c.log")) { if ($l -match '\] (ok  |FAIL) (.*)$') { Test-That "(from the log) $($Matches[2])" ($Matches[1] -ne 'FAIL') } }
                }
            }
            Wait-Helper $c
        } catch { Test-That 'the run of the case' $false "$_ $($_.ScriptStackTrace)" }
        try { Remove-Pool } catch { Test-That 'the pool goes away' $false "$_" }
        foreach ($d in @(Get-OwnDisks)) { try { Set-Attached $d $false } catch { Test-That "detach $($d.file)" $false "$_" } }
        try { if (-not $DryRun) { Clear-Journal } } catch { Test-That 'the journal of this run is gone' $false "$_" }
        if (Test-Path -LiteralPath "$Run\$c.log") { [IO.File]::AppendAllText($Log, [IO.File]::ReadAllText("$Run\$c.log"), $utf8); Remove-Item -LiteralPath "$Run\$c.log" -Force }
        if ($DryRun -and (Test-Path -LiteralPath "$Run\requests")) { [IO.File]::AppendAllText("$Out.requests", [IO.File]::ReadAllText("$Run\requests"), $utf8); Remove-Item -LiteralPath "$Run\requests" }
        # the files of this case, and nothing below a folder that a disk had
        if (-not @(Get-OwnDisks).Count) { foreach ($f in Get-ChildItem -LiteralPath $Run -File) { if ($f.Extension -in '.vhd', '.vhdx', '.cqimg', '.undo') { Remove-Item -LiteralPath $f.FullName -Force -ErrorAction SilentlyContinue } } }
        Write-Line "the case took $([int]$clock.Elapsed.TotalSeconds) s"
        Save-Results $Out
    }
} catch { $script:caseName = 'main'; Test-That 'the run' $false "$_ $($_.ScriptStackTrace)" }
finally {
    $script:caseName = 'main'
    if ($p -and -not $p.HasExited) { $p.Kill() }
    try { Remove-Pool } catch { }
    foreach ($d in @(Get-OwnDisks)) { try { Set-Attached $d $false } catch { Test-That "detach $($d.file)" $false "$_" } }
    foreach ($f in Get-ChildItem -LiteralPath $Run -Filter *.log) { [IO.File]::AppendAllText($Log, [IO.File]::ReadAllText($f.FullName), $utf8) }
    if (-not @(Get-OwnDisks).Count) { foreach ($i in 1..10) { try { Remove-Item -LiteralPath $Run -Recurse -Force; break } catch { Start-Sleep 1 } } }
    Test-That 'the virtual disks and the folder are gone' (-not (Test-Path -LiteralPath $Run) -and -not @(Get-OwnDisks).Count) $Run
}
Complete-Run 0
