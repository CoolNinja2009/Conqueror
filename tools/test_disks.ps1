# Tests the disk manager with real disks: the real ConquerorAdmin.exe, partmove.exe and ssdclone.exe, through the real protocol
# (docs/notes/disks-protocol.md). It needs an administrator. It asks nothing, shows no window and ends by itself.
#
#   tools\test_disks.ps1 -Bin build\bin\Release -Out C:\results\disks.json [-Log C:\results\disks.log] [-Only 'gpt|mbr'] [-Stops 20]
#       Makes virtual disks (VHDX) in a new folder under %TEMP%, runs one case on each at the same time, and deletes them.
#       One job at a time works on a PC (the lock of the helper), so the writes of the cases wait for each other.
#
#   tools\test_disks.ps1 -RealDisk -Serial <s> -Size <bytes> -Model <m> [-ExpectPartitions '1048576:1073741824,...'] -Bin ... -Out ...
#       ERASES that one real disk. It must be a USB disk with exactly these values, not of the system, and with exactly the partitions of
#       -ExpectPartitions (none by default). Each of them must have a readable file system without files. A disk without a readable table
#       can hold an encrypted volume, so it needs -AllowRaw. A disk with files needs -EraseNames 'a|b|c' (all names in its root folder) and
#       -EraseFiles <n> (the number of its files): only a disk with one partition and exactly these files is erased.
#       -AllowUnreadable also accepts partitions without a readable file system, as a failed run leaves them. -SurfaceClean: a run before this
#       one read the whole disk without an error, so this one does not. -Only selects cases (gpt, mbr, backup, allocate). The first step reads the whole disk and reports the bad areas with their places.
#       An allocate runs only after a complete read without an error. A large disk takes hours. When the disk goes away one time or is
#       another disk, the whole run stops.
#
#   tools\test_disks.ps1 -CheckSession -Bin ... -Out ...
#       Without rights: only the start of the helper, a status and a request that is not valid. It writes to no disk.
#
# Before each apply the script proves again that the disk is its own: for a virtual disk the bus "File Backed Virtual", the file of this run
# as its location, and the size; for a real disk the serial number, the model, the size, the bus and no system. The exit code is 0 when all
# checks pass, 1 when one fails, 2 when the test did not run.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Bin, [Parameter(Mandatory)][string]$Out, [string]$Log, [string]$Only = '.', [int]$Stops = 20, [int]$Minutes = 20,
      [switch]$RealDisk, [string]$Serial, [uint64]$Size, [string]$Model, [string]$ExpectPartitions = '', [switch]$AllowRaw, [string]$EraseNames = '', [int]$EraseFiles = -1, [switch]$AllowUnreadable, [switch]$SurfaceClean, [switch]$CheckSession,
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

Add-Type -TypeDefinition @'
using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

/* Conqueror's end of a session: the server of the two pipes of ConquerorAdmin.exe. */
public sealed class CqSession {
    NamedPipeServerStream from, to;
    Process helper;
    BlockingCollection<string> lines = new BlockingCollection<string>();
    public CqSession(string exe) {
        string name = "ConquerorDisks-" + Guid.NewGuid().ToString("N");
        from = new NamedPipeServerStream(name + "-out", PipeDirection.In, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);
        to = new NamedPipeServerStream(name + "-in", PipeDirection.Out, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);
        var i = new ProcessStartInfo(exe, "disks \\\\.\\pipe\\" + name) { UseShellExecute = false, CreateNoWindow = true };
        helper = Process.Start(i);
        if (!from.WaitForConnectionAsync().Wait(30000) || !to.WaitForConnectionAsync().Wait(30000)) {
            helper.WaitForExit(1000);
            throw new Exception("The helper didn't connect" + (helper.HasExited ? ", exit code " + helper.ExitCode : ""));
        }
        var t = new Thread(Read) { IsBackground = true };
        t.Start();
    }
    void Read() {
        try {
            var r = new StreamReader(from, new UTF8Encoding(false));
            string s;
            while ((s = r.ReadLine()) != null) lines.Add(s);
        } catch (Exception) { }
        lines.CompleteAdding();
    }
    public void Send(string line) {
        byte[] b = new UTF8Encoding(false).GetBytes(line + "\n");
        to.Write(b, 0, b.Length);
        to.Flush();
    }
    public int HelperId { get { return helper.Id; } }
    /* The next line, null after the time. */
    public string Receive(int ms) {
        string s;
        if (lines.TryTake(out s, ms)) return s;
        if (lines.IsCompleted) throw new Exception("The helper ended the session.");
        return null;
    }
    /* As when Conqueror goes away: the helper stops a job at a safe place and ends. */
    public bool Close(int ms) {
        try { to.Dispose(); } catch (IOException) { }
        bool ok = helper.WaitForExit(ms);
        from.Dispose();
        return ok;
    }
}

/* The names of a disk as the helper reads them. No access to the data: the handle has no read or write right. */
public static class CqDisk {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(Microsoft.Win32.SafeHandles.SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int got, IntPtr ov);
    static string Text(byte[] b, int len, int at) {
        int off = BitConverter.ToInt32(b, at);
        if (off <= 0 || off >= len) return "";
        int n = 0;
        while (off + n < len && b[off + n] != 0) n++;
        var s = new StringBuilder();
        foreach (char c in Encoding.UTF8.GetString(b, off, n)) if (!char.IsControl(c)) s.Append(c);
        return s.ToString().Trim();
    }
    /* serial number, model */
    public static string[] Names(int number) {
        using (var h = CreateFileW("\\\\.\\PhysicalDrive" + number, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            byte[] q = new byte[12], o = new byte[1024];
            int got;
            if (h.IsInvalid || !DeviceIoControl(h, 0x2D1400, q, q.Length, o, o.Length, out got, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception();
            got = Math.Min(got, BitConverter.ToInt32(o, 4));
            string vendor = Text(o, got, 12), product = Text(o, got, 16);
            return new[] { Text(o, got, 24), (vendor + " " + product).Trim() };
        }
    }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint QueryDosDeviceW(string n, char[] o, uint c);
    /* the volume devices of a disk, also those without a volume name, with their state. No rights, no write. */
    public static string Volumes(int number) {
        char[] all = new char[65536];
        uint len = QueryDosDeviceW(null, all, 65536);
        StringBuilder s = new StringBuilder();
        foreach (string name in new string(all, 0, (int)len).Split('\0')) {
            if (!name.StartsWith("HarddiskVolume") || name.StartsWith("HarddiskVolumeS")) continue;
            using (var h = CreateFileW("\\\\.\\" + name, 0, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
                byte[] o = new byte[1024];
                int got;
                if (h.IsInvalid || !DeviceIoControl(h, 0x560000, null, 0, o, o.Length, out got, IntPtr.Zero) || BitConverter.ToInt32(o, 8) != number) continue;
                bool offline = DeviceIoControl(h, 0x560010, null, 0, null, 0, out got, IntPtr.Zero);
                s.Append(name + " at " + BitConverter.ToInt64(o, 16) + (offline ? " offline; " : " online; "));
            }
        }
        return s.ToString();
    }
}
'@

# ---- log and checks -----------------------------------------------------------------------------------------------------------------

$script:results = New-Object Collections.ArrayList
$script:logFile = $Log
$script:caseName = 'main'
function Write-Line([string]$s) { [IO.File]::AppendAllText($script:logFile, ('{0:HH:mm:ss.fff} [{1}] {2}{3}' -f (Get-Date), $script:caseName, $s, "`r`n"), $utf8) }
function Test-That([string]$what, [bool]$ok, [string]$detail = '') {
    [void]$script:results.Add([pscustomobject]@{ case = $script:caseName; check = $what; ok = $ok; detail = $detail })
    Write-Line ('{0} {1} {2}' -f $(if ($ok) { 'ok  ' } else { 'FAIL' }), $what, $detail)
}
function Add-Note([string]$what, [string]$detail) {      # not a check: something that this run could not prove
    [void]$script:results.Add([pscustomobject]@{ case = $script:caseName; check = $what; ok = $null; detail = $detail })
    Write-Line "note $what $detail"
}
function Save-Results([string]$path) { [IO.File]::WriteAllText($path, (ConvertTo-Json -InputObject @($script:results) -Depth 4), $utf8) }

# ---- the target ---------------------------------------------------------------------------------------------------------------------
# A target is @{ kind = 'vhd'; file; size } or @{ kind = 'real'; serial; model; size; path; unique }. Its number comes from Windows each time.
# The first check of a real disk (Confirm-RealDisk) keeps its device path and unique name, and each later check compares them.

$script:lost = $null      # why a run on a real disk must not continue
function Get-Target($t) {
    if ($script:lost) { throw $script:lost }
    try { Find-Target $t } catch {
        if ($t.kind -eq 'real') { $script:lost = "The run on the real disk stops: $_" }
        throw
    }
}
function Find-Target($t) {
    $all = @(Get-Disk)
    if ($t.kind -eq 'vhd') {
        if (-not $t.file.StartsWith($Run + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "The file $($t.file) isn't of this run." }
        $mine = @($all | Where-Object { $_.BusType -eq 'File Backed Virtual' -and $_.Location -eq $t.file })
    } else {
        $mine = @($all | Where-Object { $_.BusType -eq 'USB' -and $_.Size -eq $t.size } | Where-Object { $n = [CqDisk]::Names($_.Number); $n[0] -ceq $t.serial -and $n[1] -ceq $t.model })
    }
    if ($mine.Count -ne 1) { throw "The target isn't there exactly one time ($($mine.Count))." }
    $d = $mine[0]
    if ($d.Size -ne $t.size) { throw "The target has the size $($d.Size), not $($t.size)." }
    if ($d.IsSystem -or $d.IsBoot) { throw 'The target is a disk of the system.' }
    if ($t.kind -eq 'real' -and $t.confirmed -and ($d.Path -cne $t.path -or $d.UniqueId -cne $t.unique)) { throw 'The target is at another place or is another disk.' }
    $d
}

# $d is a disk that Get-Target proved: no second question to Windows, which could answer for another disk
function Get-DiskRef($d) {
    $n = [CqDisk]::Names($d.Number)
    $style = switch ([string]$d.PartitionStyle) { 'RAW' { 'blank' } 'MBR' { 'mbr' } 'GPT' { 'gpt' } default { throw "Style $($d.PartitionStyle)" } }
    $guid = if ($style -eq 'gpt') { $d.Guid.Trim('{}').ToLowerInvariant() } else { $null }
    [ordered]@{ number = [int]$d.Number; serial = $n[0]; model = $n[1]; size = [uint64]$d.Size; guid = $guid; style = $style }
}
# The partitions of a disk object. "No partition" is an answer only when the disk says the same: a failed question is an error.
function Get-PartsOf($d) {
    foreach ($i in 1..20) {
        $count = (Get-Disk -Number $d.Number -ErrorAction Stop).NumberOfPartitions
        $p = @(try { Get-Partition -DiskNumber $d.Number -ErrorAction Stop | Sort-Object Offset } catch { if ("$($_.FullyQualifiedErrorId)" -notlike 'CmdletizationQuery_NotFound*') { throw } })
        if ($p.Count -eq $count) { return $p }
        if ($i -eq 8) { try { Update-Disk -Number $d.Number -ErrorAction Stop } catch { } }      # Windows reads the table again. It writes nothing.
        Start-Sleep -Milliseconds 250                            # the table changed a moment ago
    }
    throw "Windows shows $($p.Count) partitions, but the disk $($d.Number) has $count."
}
function Get-Parts($t) { @(Get-PartsOf (Get-Target $t)) }
# The data partitions: without the reserved ones
function Get-Data($t) { @(Get-Parts $t | Where-Object { $_.Type -ne 'Reserved' -and $_.Type -ne 'System' -and $_.Type -ne 'Recovery' }) }
function Get-PartRef($p) {
    $guid = if ($p.Guid) { ([string]$p.Guid).Trim('{}').ToLowerInvariant() } else { $null }
    [ordered]@{ number = [int]$p.PartitionNumber; start = [uint64]$p.Offset; length = [uint64]$p.Size; guid = $guid }
}
function Get-Vol($p) {
    foreach ($i in 1..40) {
        $v = @(Get-Volume -Partition $p -ErrorAction SilentlyContinue)
        if ($v.Count -eq 1) { return $v[0] }
        Start-Sleep -Milliseconds 250
    }
    throw "The partition $($p.PartitionNumber) has no volume."
}

# ---- the session --------------------------------------------------------------------------------------------------------------------

$script:s = $null
$script:id = 0
function Open-Session {
    $script:s = New-Object CqSession (Join-Path $Bin 'ConquerorAdmin.exe')
    $r = Receive-Event 0 60
    if ($r.event -ne 'ready' -or $r.v -ne 1) { throw "No ready: $($r | ConvertTo-Json -Compress)" }
    $r
}
function Close-Session {
    if ($script:s) { $ok = $script:s.Close(180000); $script:s = $null; Test-That 'the helper ends with its session' $ok }
}
function Send-Request($o) {
    $line = ConvertTo-Json $o -Compress -Depth 8
    Write-Line "> $line"
    $script:s.Send($line)
}
function Receive-Event([int]$want, [int]$seconds) {
    $until = (Get-Date).AddSeconds($seconds)
    while ((Get-Date) -lt $until) {
        $line = $script:s.Receive(500)
        if ($null -eq $line) { continue }
        Write-Line "< $line"
        $e = ConvertFrom-Json $line
        if (-not $want -or (($e.PSObject.Properties.Name -contains 'id') -and $e.id -eq $want)) { return $e }
    }
    throw "No event for $want in $seconds s."
}
function Test-Code($e, [string]$code) { $e.event -eq 'error' -and $e.code -eq $code }
# "busy" can come from another case: its journal is in the middle of a write. -Once: the caller wants this answer.
function New-Plan([string]$op, $diskRef, $partRef, $values, [switch]$Once) {
    foreach ($try in 1..60) {
        $script:id++
        $o = [ordered]@{ v = 1; id = $script:id; req = 'plan'; op = $op; disk = $diskRef }
        if ($partRef) { $o.part = $partRef }
        $o.args = if ($values) { $values } else { @{} }
        Send-Request $o
        $e = Receive-Event $script:id 300
        if ($Once -or -not (Test-Code $e 'busy')) { return $e }
        Start-Sleep -Milliseconds 700
    }
    $e
}

# Plans and applies on a target of this run. $during gets each progress event. The result: the last event.
function Invoke-Op($t, [string]$op, $part, $values, [scriptblock]$during, $target) {
    $until = (Get-Date).AddMinutes($Minutes)
    while ($true) {
        $d = Get-Target $t
        if ($target) { $d2 = Get-Target $target; $values.target = Get-DiskRef $d2 }
        $p = New-Plan $op (Get-DiskRef $d) $(if ($part) { Get-PartRef $part }) $values
        if ($p.event -eq 'plan' -and -not $p.can_apply) { return $p }
        if ($p.event -eq 'plan') {
            $now = Get-Target $t                                 # the proof, right before the write
            if ($target -and (Get-Target $target).Number -ne $d2.Number) { throw 'The second disk got another number.' }
            if ($now.Number -ne $d.Number) { throw 'The target got another number.' }
            $script:id++
            Send-Request ([ordered]@{ v = 1; id = $script:id; req = $(if ($op -eq 'resume') { 'resume' } else { 'apply' }); plan = $p.plan })
            do {
                $p = Receive-Event $script:id 900
                if ($p.event -eq 'progress' -and $during) { & $during $p }
            } while ($p.event -eq 'progress' -or $p.event -eq 'warning')
        }
        if ($t.kind -eq 'real' -and (Test-Code $p 'identity')) {
            $script:lost = "The run on the real disk stops: the helper doesn't accept its identity for $op."
            throw $script:lost
        }
        # another case works now, or its journal is in the middle of a write
        if ((Test-Code $p 'busy') -and (Get-Date) -lt $until) { Start-Sleep -Milliseconds 700; continue }
        return $p
    }
}
function Test-Op([string]$what, $t, [string]$op, $part, $values, $target) {
    $e = Invoke-Op $t $op $part $values $null $target
    $ok = $e.event -eq 'done'
    Test-That $what $ok $(if ($ok) { "$($e.seconds) s" } else { ConvertTo-Json $e -Compress -Depth 6 })
    if ($t.kind -eq 'real') { Write-Line "volumes: $(try { [CqDisk]::Volumes((Get-Target $t).Number) } catch { $_ })" }
    $ok
}

# ---- files -------------------------------------------------------------------------------------------------------------------------

# The root of a partition of a target. The disk is proved again, and the letter must lead back to the same partition.
function Get-Root($t, $part) {
    $d = Get-Target $t
    $p = @(Get-PartsOf $d | Where-Object { $_.Offset -eq $part.Offset })
    if ($p.Count -ne 1 -or -not $p[0].DriveLetter) { throw "The partition at $($part.Offset) has no letter." }
    $back = @(Get-Partition -DriveLetter $p[0].DriveLetter -ErrorAction Stop)
    if ($back.Count -ne 1 -or $back[0].DiskNumber -ne $d.Number -or $back[0].Offset -ne $part.Offset) { throw "The letter $($p[0].DriveLetter) is of another partition." }
    if ((Get-Target $t).Number -ne $d.Number) { throw 'The target got another number.' }
    "$($p[0].DriveLetter):\"
}
function New-Files([string]$root, [int]$mb) {
    $rng = New-Object Security.Cryptography.RNGCryptoServiceProvider
    $b = New-Object byte[] 1048576
    [void][IO.Directory]::CreateDirectory("${root}data\sub")
    $list = @{}
    for ($i = 0; $mb -gt 0; $i++) {
        $n = [Math]::Min($mb, 1 + ($i * 7) % 16)
        $mb -= $n
        $name = if ($i % 2) { "data\f$i.bin" } else { "data\sub\f$i.bin" }
        $f = New-Object IO.FileStream "$root$name", 'Create', 'Write', 'None', 1048576, 'WriteThrough'
        for ($k = 0; $k -lt $n; $k++) { $rng.GetBytes($b); $f.Write($b, 0, $b.Length) }
        $f.Dispose()
        $list[$name] = (Get-FileHash -LiteralPath "$root$name" -Algorithm SHA256).Hash
    }
    $list
}
function Test-Files([string]$what, [string]$root, $list) {
    $bad = @($list.Keys | Where-Object { -not (Test-Path -LiteralPath "$root$_") -or (Get-FileHash -LiteralPath "$root$_" -Algorithm SHA256).Hash -ne $list[$_] })
    Test-That $what ($bad.Count -eq 0 -and $list.Count -gt 0) $(if ($bad.Count) { "different: $($bad -join ', ')" } else { "$($list.Count) files" })
}
function Get-FreeLetter {
    $used = @([IO.DriveInfo]::GetDrives() | ForEach-Object { $_.Name[0] })
    # the cases run at the same time, so each one starts at another letter
    $all = 'YXWVUTSRQPONMLK'
    $from = [Math]::Max(0, [Array]::IndexOf(@($plan.Keys), $script:caseName))
    for ($i = 0; $i -lt $all.Length; $i++) { $c = $all[($from + $i) % $all.Length]; if ($used -notcontains $c) { return [string]$c } }
    throw 'No letter is free.'
}

# ---- the cases ---------------------------------------------------------------------------------------------------------------------

# Our setup failed, and the results say so. Windows itself now prepares this virtual disk, so the other operations still get their test.
# Parts: @('name', MB, 'NTFS'). 0 MB: all of the disk.
function Set-LayoutByWindows($t, [string]$style, $parts) {
    if ($t.kind -ne 'vhd') { return $false }
    Add-Note 'prepare' 'Windows prepared this virtual disk, not the helper.'
    $d = Get-Target $t
    if ([string]$d.PartitionStyle -ne 'RAW') { Clear-Disk -Path $d.Path -RemoveData -RemoveOEM -Confirm:$false -ErrorAction Stop; $d = Get-Target $t }
    if ([string]$d.PartitionStyle -eq 'RAW') { Initialize-Disk -Path $d.Path -PartitionStyle $style.ToUpperInvariant() -ErrorAction Stop }
    $d = Get-Target $t
    foreach ($p in @(Get-PartsOf $d)) { Remove-Partition -InputObject $p -Confirm:$false -ErrorAction Stop }      # the reserved one of Windows
    $at = $MiB
    foreach ($q in $parts) {
        $size = if ($q[1]) { $q[1] * $MiB } else { [uint64]([Math]::Floor($d.Size / $MiB) - 2) * $MiB }
        $p = New-Partition -DiskPath (Get-Target $t).Path -Offset $at -Size $size -AssignDriveLetter -ErrorAction Stop
        [void](Format-Volume -Path (Get-Vol $p).Path -FileSystem $(if ($q.Count -gt 2) { $q[2] } else { 'NTFS' }) -NewFileSystemLabel $q[0] -Force -Confirm:$false -ErrorAction Stop)
        $at += $size
    }
    $true
}
function New-Setup([string]$what, $t, [string]$style, [string]$fs, [string]$label) {
    if (Test-Op $what $t 'setup' $null ([ordered]@{ style = $style; fs = $fs; label = $label })) { return $true }
    Set-LayoutByWindows $t $style @(, @($label, 0, $fs))
}

# A new GPT disk with these partitions: @('name', MB), or @('name', MB, 'exFAT'), ...
function New-Layout($t, $parts) {
    if (New-OwnLayout $t $parts) { return $true }
    Set-LayoutByWindows $t 'gpt' $parts
}
function New-OwnLayout($t, $parts) {
    if (-not (Test-Op 'prepare: setup' $t 'setup' $null ([ordered]@{ style = 'gpt'; fs = 'NTFS'; label = 'All' }))) { return $false }
    if (-not (Test-Op 'prepare: delete' $t 'delete' @(Get-Data $t)[0] $null)) { return $false }
    $at = $MiB
    foreach ($q in $parts) {
        if (-not (Test-Op "prepare: create $($q[0])" $t 'create' $null ([ordered]@{ offset = [uint64]$at; size = $q[1] * $MiB; fs = $(if ($q.Count -gt 2) { $q[2] } else { 'NTFS' }); label = $q[0]; letter = 'auto' }))) { return $false }
        $at += $q[1] * $MiB
    }
    $true
}

# Each operation of the protocol for one style.
function Test-Style($t, [string]$style) {
    $gpt = $style -eq 'gpt'
    if (-not (New-Setup "setup $style" $t $style 'NTFS' 'First')) { return }
    $p = @(Get-Data $t)
    $v = Get-Vol $p[0]
    Test-That 'setup gives one NTFS volume with its name and a letter' ($p.Count -eq 1 -and $v.FileSystem -eq 'NTFS' -and $v.FileSystemLabel -eq 'First' -and $v.DriveLetter) "$($v.FileSystem) $($v.FileSystemLabel)"
    Test-That "the disk is $style" ((Get-Target $t).PartitionStyle -eq $style)
    # Without a serial number and a GUID, the helper must refuse each operation that loses data
    $named = $gpt -or [CqDisk]::Names((Get-Target $t).Number)[0]
    if ($named) {                                                # a small partition, so also a large real disk is fast
        [void](Test-Op 'delete the only partition' $t 'delete' $p[0] $null)
        Test-That 'the table is empty' (@(Get-Parts $t).Count -eq 0)
        [void](Test-Op 'create NTFS with a letter' $t 'create' $null ([ordered]@{ offset = $MiB; size = 1200 * $MiB; fs = 'NTFS'; label = 'First'; letter = 'auto' }))
        $p = @(Get-Data $t)
        if ($p.Count -ne 1) { Test-That 'one partition is there' $false; return }
    }
    $files = New-Files (Get-Root $t $p[0]) 24

    $r = New-Plan 'resize' (Get-DiskRef (Get-Target $t)) (Get-PartRef $p[0]) $null
    Test-That 'a resize without a size gives the range' ($r.event -eq 'plan' -and $r.min -gt 0 -and $r.max -ge $p[0].Size - $MiB -and -not $r.can_apply) "$($r.min) to $($r.max)"
    if ($r.event -ne 'plan') {                                   # does Windows itself give a range, now, later, or after a new look at the disks?
        foreach ($try in 'now', 'after 5 seconds', 'after Update-HostStorageCache') {
            if ($try -like '*seconds') { Start-Sleep 5 } elseif ($try -like '*Cache') { Update-HostStorageCache }
            $n = (Get-Target $t).Number
            try { $s = Get-PartitionSupportedSize -DiskNumber $n -PartitionNumber $p[0].PartitionNumber -ErrorAction Stop; $s = "$($s.SizeMin) to $($s.SizeMax)" } catch { $s = "$($_.FullyQualifiedErrorId) $_" }
            Add-Note "the range from Windows, $try" $s
        }
    }
    $low = if ($r.min) { [uint64]([Math]::Ceiling($r.min / $MiB) * $MiB) } else { 0 }
    $new = [uint64][Math]::Max(900 * $MiB, $low)
    [void](Test-Op 'resize: smaller' $t 'resize' $p[0] @{ size = $new })
    $p = @(Get-Data $t)
    Test-That 'the partition has the new size' ([Math]::Abs([double]$p[0].Size - $new) -lt $MiB) "$($p[0].Size)"
    Test-Files 'the files are correct after resize: smaller' (Get-Root $t $p[0]) $files
    [void](Test-Op 'resize: larger' $t 'resize' $p[0] @{ size = $new + 100 * $MiB })
    $p = @(Get-Data $t)
    Test-Files 'the files are correct after resize: larger' (Get-Root $t $p[0]) $files

    $at = [uint64]([Math]::Ceiling(($p[0].Offset + $p[0].Size) / $MiB) * $MiB)
    $r = New-Plan 'create' (Get-DiskRef (Get-Target $t)) $null ([ordered]@{ offset = $p[0].Offset; size = 100 * $MiB; fs = 'NTFS'; label = ''; letter = 'none' })
    Test-That 'create on a used place is refused' ($r.event -eq 'error' -or -not $r.can_apply)
    [void](Test-Op 'create exFAT without a letter' $t 'create' $null ([ordered]@{ offset = $at; size = 300 * $MiB; fs = 'exFAT'; label = 'Second'; letter = 'none' }))
    $p = @(Get-Data $t)
    $two = @($p | Where-Object { $_.Offset -eq $at })
    Test-That 'the new partition is at its place' ($two.Count -eq 1 -and $two[0].Size -eq 300 * $MiB)
    if (-not $two.Count) { return }
    $v = Get-Vol $two[0]
    Test-That 'it has its file system and name, and no letter' ($v.FileSystem -eq 'exFAT' -and $v.FileSystemLabel -eq 'Second' -and -not $v.DriveLetter)
    [void](Test-Op 'label' $t 'label' $two[0] @{ label = 'Name 2' })
    Test-That 'the name is new' ((Get-Vol $two[0]).FileSystemLabel -eq 'Name 2')
    if ($style -eq 'gpt') {                                      # an MBR disk without a serial number gets no format
        [void](Test-Op 'format without a letter' $t 'format' $two[0] ([ordered]@{ fs = 'exFAT'; label = 'Name 3'; full = $false }))
        $two = @(Get-Data $t | Where-Object { $_.Offset -eq $at })
        $v = Get-Vol $two[0]
        Test-That 'it has the new name, and still no letter' ($v.FileSystem -eq 'exFAT' -and $v.FileSystemLabel -eq 'Name 3' -and -not $v.DriveLetter)
    }
    $letter = Get-FreeLetter
    if (-not (Test-Op 'letter' $t 'letter' $two[0] @{ letter = $letter })) { return }
    # without this letter on our partition, "${letter}:\" can be a disk of the user
    $root = Get-Root $t $two[0]
    Test-That 'the letter opens the volume' ($root -eq "${letter}:\" -and [IO.Directory]::Exists($root))
    # a second letter takes the place of the first
    $letter = Get-FreeLetter
    if (-not (Test-Op 'another letter' $t 'letter' $two[0] @{ letter = $letter })) { return }
    Test-That 'only the new letter is there' ((Get-Root $t $two[0]) -eq "${letter}:\" -and -not [IO.Directory]::Exists($root) -and [IO.Directory]::Exists("${letter}:\"))
    $r = New-Plan 'letter' (Get-DiskRef (Get-Target $t)) (Get-PartRef $two[0]) @{ letter = 'C' }
    Test-That 'a letter that is in use is refused' ($r.event -eq 'plan' -and -not $r.can_apply)
    $kept = New-Files (Get-Root $t $two[0]) 5
    if ($named) {
        # an open file stops a format and a delete
        $f = [IO.File]::Open("$(Get-Root $t $two[0])data\open.txt", 'Create', 'ReadWrite', 'None')
        $r = Invoke-Op $t 'format' $two[0] ([ordered]@{ fs = 'NTFS'; label = 'No'; full = $false })
        Test-That 'an open file stops the format' ($r.event -ne 'done') (ConvertTo-Json $r -Compress -Depth 6)
        $f.Dispose()
        Test-Files 'the files are correct after the refused format' (Get-Root $t $two[0]) $kept
        [void](Test-Op 'format FAT32' $t 'format' $two[0] ([ordered]@{ fs = 'FAT32'; label = 'FAT'; full = $false }))
        $v = Get-Vol $two[0]
        Test-That 'the partition has FAT32 and no files' ($v.FileSystem -eq 'FAT32' -and -not (Test-Path "$(Get-Root $t $two[0])data"))
        # a virtual disk takes its space when it needs it, and Windows permits no full NTFS format there
        $full = [ordered]@{ fs = 'NTFS'; label = 'Full'; full = $true }
        if ($t.kind -eq 'vhd') {
            $r = Invoke-Op $t 'format' $two[0] $full
            Test-That 'the plan refuses a full NTFS format here' ($r.event -eq 'plan' -and @($r.checks | Where-Object { $_.id -eq 'full' -and $_.status -eq 'fail' }).Count -eq 1) (ConvertTo-Json $r -Compress -Depth 6)
            $full.full = $false
        }
        [void](Test-Op "format NTFS, full: $($full.full)" $t 'format' $two[0] $full)
        Test-That 'the partition has NTFS' ((Get-Vol $two[0]).FileSystem -eq 'NTFS')
    } else {
        foreach ($op in 'format', 'delete') {
            $r = New-Plan $op (Get-DiskRef (Get-Target $t)) (Get-PartRef $two[0]) $(if ($op -eq 'format') { [ordered]@{ fs = 'FAT32'; label = 'FAT'; full = $false } })
            Test-That "$op without an identity is refused" (Test-Code $r 'identity')
        }
        Add-Note 'format and delete' 'This disk has no serial number and no GUID, so the helper refuses them. A real disk with a serial number can prove them.'
        Test-Files 'the files are correct after the refused operations' (Get-Root $t $two[0]) $kept
    }
    [void](Test-Op 'letter: none' $t 'letter' $two[0] @{ letter = $null })
    Test-That 'the letter is gone' (-not @(Get-Data $t | Where-Object { $_.Offset -eq $at })[0].DriveLetter)
    if ($named) {
        [void](Test-Op 'delete' $t 'delete' $two[0] $null)
        Test-That 'the partition is gone' (@(Get-Parts $t | Where-Object { $_.Offset -eq $at }).Count -eq 0)
    }
    Test-Files 'the first partition has its files at the end' (Get-Root $t $p[0]) $files
}

# A full format reads all sectors. Only NTFS refuses it on a VHDX (also on one with its full size on the drive), so a real disk must
# prove NTFS (Test-Style does it on its small partition: a full format of a whole stick takes about an hour).
function Test-Full($t) {
    if (-not (New-Setup 'setup gpt' $t 'gpt' 'NTFS' 'First')) { return }
    foreach ($letter in 'as it is', 'none') {
        if ($letter -eq 'none') { [void](Test-Op 'letter: none' $t 'letter' @(Get-Data $t)[0] @{ letter = $null }) }
        foreach ($fs in 'exFAT', 'FAT32') {
            $name = "FULL $($fs.Length)"
            [void](Test-Op "format $fs, full, letter $letter" $t 'format' @(Get-Data $t)[0] ([ordered]@{ fs = $fs; label = $name; full = $true }))
            $p = @(Get-Data $t)[0]
            $v = Get-Vol $p
            Test-That "it has $fs and its name, letter $letter" ($v.FileSystem -eq $fs -and $v.FileSystemLabel -eq $name -and [bool]$p.DriveLetter -eq ($letter -ne 'none'))
        }
    }
}

function Test-Blank($t) {
    $ref = Get-DiskRef (Get-Target $t)
    Test-That 'the new disk is blank' ($ref.style -eq 'blank')
    $r = New-Plan 'create' $ref $null ([ordered]@{ offset = $MiB; size = 100 * $MiB; fs = 'NTFS'; label = ''; letter = 'auto' })
    Test-That 'create on a blank disk is refused' (Test-Code $r 'unsupported') (ConvertTo-Json $r -Compress -Depth 6)
    foreach ($change in @(@{ size = $ref.size + 512 }, @{ serial = 'OTHER' }, @{ model = 'Other' }, @{ style = 'gpt' }, @{ number = 999 })) {
        $bad = [ordered]@{}
        foreach ($k in $ref.Keys) { $bad[$k] = $ref[$k] }
        foreach ($k in $change.Keys) { $bad[$k] = $change[$k] }
        $r = New-Plan 'setup' $bad $null ([ordered]@{ style = 'gpt'; fs = 'NTFS'; label = '' })
        Test-That "setup with another $($change.Keys) is refused" ($r.event -eq 'error' -and $r.code -in 'identity', 'protocol') $r.code
    }
    [void](New-Setup 'setup exFAT' $t 'gpt' 'exFAT' 'Stick')
    Test-That 'exFAT is there' ((Get-Vol @(Get-Data $t)[0]).FileSystem -eq 'exFAT')
    [void](New-Setup 'setup again, over partitions' $t 'mbr' 'NTFS' 'Again')
    Test-That 'the disk has one NTFS partition in an MBR table' ((Get-Target $t).PartitionStyle -eq 'MBR' -and (Get-Vol @(Get-Data $t)[0]).FileSystem -eq 'NTFS')
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'health'; disk = (Get-DiskRef (Get-Target $t)) })
    $r = Receive-Event $script:id 60
    Test-That 'health answers' ($r.event -eq 'health') $r.level
}

# The system disk: only plans. No line of this case sends an apply.
function Test-System {
    $c = Get-Partition -DriveLetter $env:SystemDrive[0]
    $system = Get-Disk -Number $c.DiskNumber
    $ref = Get-DiskRef $system
    $part = Get-PartRef $c
    $plans = @(@('delete', $part, $null), @('format', $part, [ordered]@{ fs = 'NTFS'; label = ''; full = $false }), @('letter', $part, @{ letter = $null }),
               @('resize', $part, $null), @('setup', $null, [ordered]@{ style = 'gpt'; fs = 'NTFS'; label = '' }))
    foreach ($q in $plans) {
        $r = New-Plan $q[0] $ref $q[1] $q[2]
        Test-That "$($q[0]) on the system disk is refused" (Test-Code $r 'check') $(if ($r.event -eq 'error') { $r.code } else { $r.event })
    }
    foreach ($p in @(Get-PartsOf $system)) {
        if ($p.Offset -eq $c.Offset) { continue }
        $r = New-Plan 'delete' $ref (Get-PartRef $p) $null
        Test-That "delete of partition $($p.PartitionNumber) of the system disk is refused" ($r.event -eq 'error')
    }
}

# A plan, then another disk with the same number. The other disk must get no write.
function Test-Swap($list) {
    $blank, $data, $other = $list
    # three blank disks with one size, and nothing that tells them apart
    $r = New-Plan 'setup' (Get-DiskRef (Get-Target $blank)) $null ([ordered]@{ style = 'gpt'; fs = 'NTFS'; label = '' })
    Test-That 'setup of a disk with a twin is refused' ((Test-Code $r 'identity') -and $r.message -like 'Two disks*') (ConvertTo-Json $r -Compress -Depth 6)
    foreach ($t in $list) { Set-Attached $t $false }
    $files = @{}
    foreach ($t in $data, $other) {
        Set-Attached $t $true
        [void](New-Setup 'prepare' $t 'gpt' 'NTFS' 'Keep')
        $files[$t.file] = New-Files (Get-Root $t @(Get-Data $t)[0]) 8
        Set-Attached $t $false
    }
    $cases = @(@($blank, $data, 'setup'), @($data, $other, 'format'), @($data, $other, 'setup'), @($other, $data, 'delete'), @($data, $blank, 'format'))
    foreach ($q in $cases) {
        $a, $b, $op = $q
        Set-Attached $a $true
        $n = (Get-Target $a).Number
        $part = if ($op -ne 'setup') { Get-PartRef @(Get-Data $a)[0] }
        $values = switch ($op) { 'setup' { [ordered]@{ style = 'gpt'; fs = 'NTFS'; label = 'WRONG' } } 'format' { [ordered]@{ fs = 'NTFS'; label = 'WRONG'; full = $false } } default { $null } }
        $p = New-Plan $op (Get-DiskRef (Get-Target $a)) $part $values
        Test-That "swap ${op}: the plan is good" ($p.event -eq 'plan' -and $p.can_apply)
        Set-Attached $a $false
        Set-Attached $b $true
        do {
            $e = $null
            $m = (Get-Target $b).Number                          # also the proof: both disks are of this run
            # the old number can now be of any other disk, so no apply goes out for it
            if ($m -ne $n) { Add-Note "swap $op" "Windows gave the number $m, not $n. This case sent no apply."; break }
            if ($p.event -ne 'plan') { Add-Note "swap $op" 'The second plan was not good. This case sent no apply.'; break }
            $script:id++
            Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'apply'; plan = $p.plan })
            $e = Receive-Event $script:id 300
            if (Test-Code $e 'busy') {                           # the plan is used: swap back and plan again
                Set-Attached $b $false; Set-Attached $a $true
                Start-Sleep 1
                $n = (Get-Target $a).Number
                $p = New-Plan $op (Get-DiskRef (Get-Target $a)) $part $values
                Set-Attached $a $false; Set-Attached $b $true
            }
        } while (Test-Code $e 'busy')
        if ($e) {
            Test-That "swap ${op}: the apply is refused" (Test-Code $e 'identity') (ConvertTo-Json $e -Compress)
            if ($b.file -eq $blank.file) { Test-That 'the blank disk is still blank' ((Get-DiskRef (Get-Target $b)).style -eq 'blank') }
            else { Test-Files "swap ${op}: the other disk has its files" (Get-Root $b @(Get-Data $b)[0]) $files[$b.file] }
        }
        Set-Attached $b $false
    }
}

# ---- an allocate -------------------------------------------------------------------------------------------------------------------

# The text of the journal, '' when there is none. The helper and the engine must be able to replace it at any time.
function Read-Journal {
    try { $f = New-Object IO.FileStream $journal, 'Open', 'Read', 'ReadWrite, Delete' }
    catch { if ($_.Exception.InnerException -is [IO.FileNotFoundException] -or $_.Exception.InnerException -is [IO.DirectoryNotFoundException]) { return '' }; throw }
    try { (New-Object IO.StreamReader $f).ReadToEnd() } finally { $f.Dispose() }
}
# The GUID of the disk of the journal
function Get-JournalDisk { if ((Read-Journal) -match '(?m)^disk_guid=(\S+)') { $Matches[1].Trim('{}').ToLowerInvariant() } else { '' } }
# A journal of a disk that no case of this run has: it is of the user
function Test-UserJournal {
    if (-not (Read-Journal)) { return $false }
    $guids = @(Get-ChildItem -LiteralPath $Run -Filter *.guid | ForEach-Object { [IO.File]::ReadAllText($_.FullName).Trim() })
    $guids -notcontains (Get-JournalDisk)
}

# Three partitions with files: A gets space, B must move, C gives it. $null: something did not work, and it is in the results.
function New-Work($t, $mb, [string]$middle = 'NTFS', [int]$cluster = 0) {
    if ($t.kind -eq 'real' -and $t.surface -ne 'clean') { Add-Note 'allocate' "This case did not run. The surface of the disk: $($t.surface)"; return }
    if (Test-UserJournal) { Add-Note 'allocate' 'An interrupted job of the user is on this PC. This case did not run.'; return }
    if (-not (New-Layout $t @(@('A', 400), @('B', 900, $middle), @('C', 1400)))) { return }
    $p = @(Get-Data $t)
    if ($p.Count -ne 3) { Test-That 'three partitions' $false; return }
    if ($cluster) { foreach ($x in $p) { Set-Cluster $t $x $cluster } }
    $guid = (Get-DiskRef (Get-Target $t)).guid
    [IO.File]::WriteAllText("$Run\$script:caseName.guid", $guid)      # so the end of the run knows our journal
    $w = @{ t = $t; guid = $guid; ids = @($p | ForEach-Object { $_.Guid }); files = @{} }
    for ($i = 0; $i -lt 3; $i++) { $w.files[$w.ids[$i]] = New-Files (Get-Root $t $p[$i]) @($mb)[$i % @($mb).Count] }
    $w
}
function Find-Part($w, [int]$i) { @(Get-Data $w.t | Where-Object { $_.Guid -eq $w.ids[$i] })[0] }
function Test-Work($w, [string]$when) { foreach ($i in 0..2) { Test-Files "$when, $($i + 1)" (Get-Root $w.t (Find-Part $w $i)) $w.files[$w.ids[$i]] } }
function Test-OurJournal($w) { (Get-JournalDisk) -eq $w.guid }
function Start-Allocate($w, [scriptblock]$during) {
    $a = Find-Part $w 0
    $w.size = $a.Size
    $c = Find-Part $w 2
    Invoke-Op $w.t 'allocate' $a ([ordered]@{ from = [int]$c.PartitionNumber; from_start = [uint64]$c.Offset; size = 16 * $MiB }) $during
}
# After an interruption: the status, no other job on this disk, then the rest of the job
function Resume-Work($w, [string]$what) {
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'status' })
    $r = Receive-Event $script:id 60
    Test-That "${what}: the status shows the interrupted job" ($r.job -and $r.job.error -eq 'interrupted') (ConvertTo-Json $r -Compress)
    $r = New-Plan 'setup' (Get-DiskRef (Get-Target $w.t)) $null ([ordered]@{ style = 'gpt'; fs = 'NTFS'; label = '' }) -Once
    Test-That "${what}: the disk accepts only the resume" (Test-Code $r 'busy') (ConvertTo-Json $r -Compress -Depth 6)
    Invoke-Op $w.t 'resume' $null $null
}
function Test-Allocated($w, [string]$what, $e) {
    $ok = $e.event -eq 'done'
    Test-That "$what ends" $ok $(if (-not $ok) { ConvertTo-Json $e -Compress -Depth 6 })
    if (-not $ok) { return $false }
    Test-That "${what}: no journal is left, A is larger" (-not (Test-OurJournal $w) -and (Find-Part $w 0).Size -ge $w.size + 15 * $MiB)
    Test-Work $w "${what}: the files are correct"
    $true
}
function Test-Volumes($t) {
    foreach ($x in @(Get-Data $t)) {
        $root = Get-Root $t $x
        if ($t.kind -eq 'vhd') { $r = [string](Repair-Volume -DriveLetter $root[0] -Scan) } else {
            # Windows makes no snapshot of a removable disk, and Repair-Volume needs one. Without options, chkdsk changes nothing.
            $text = & "$env:SystemRoot\System32\chkdsk.exe" $root.Substring(0, 2) 2>&1 | Out-String
            $r = if ($LASTEXITCODE -eq 0) { 'NoErrorsFound' } else { "chkdsk $LASTEXITCODE $text" }
        }
        Test-That "the file system of partition $($x.PartitionNumber) has no errors" ($r -eq 'NoErrorsFound') "$r"
    }
}

# The last partition gives space to the first one, so the engine moves the middle one, with stops at random points.
function Test-Allocate($t, [int]$stops, [int]$mb, [int]$cluster = 0) {
    $w = New-Work $t $mb 'NTFS' $cluster
    if (-not $w) { return }
    $seconds = 2.0
    $did = @{ stopped = 0; closed = 0; done = 0; again = 0 }
    $random = New-Object Random
    foreach ($i in 0..$stops) {
        # the first run has no stop and gives the time for the random points
        $close = $i -and $i % 5 -eq 0
        $when = if ($i) { $random.NextDouble() * $seconds * $(if ($close) { 0.6 } else { 0.95 }) } else { 1e9 }
        $script:hit = $false
        $script:jobClock = $null
        $during = {
            param($e)
            if (-not $script:jobClock) { $script:jobClock = [Diagnostics.Stopwatch]::StartNew() }
            if (-not $script:hit -and $script:jobClock.Elapsed.TotalSeconds -ge $when) {
                $script:hit = $true
                if ($close) { throw 'close' }
                Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'stop' })
            }
        }
        try { $e = Start-Allocate $w $during }
        catch {
            if ($_.Exception.Message -ne 'close') { throw }
            Close-Session                                        # Conqueror goes away in the middle of the job
            [void](Open-Session)
            $e = [pscustomobject]@{ event = if (Test-OurJournal $w) { 'closed' } elseif ((Find-Part $w 0).Size -gt $w.size) { 'done' } else { 'stopped' }; resumable = $false }
        }
        if (-not $i -and $script:jobClock) { $seconds = [Math]::Max(0.3, $script:jobClock.Elapsed.TotalSeconds) }
        if ($e.event -eq 'stopped' -and -not $e.resumable) { $did.again++; Test-Work $w "stop $i before the first change: the files are correct"; continue }
        if ($e.event -eq 'stopped' -or $e.event -eq 'closed') {
            $did[[string]$e.event]++
            $e = Resume-Work $w "stop $i"
        }
        if (-not (Test-Allocated $w "allocate $i" $e)) { return }
        $did.done++
    }
    Add-Note 'stops' ("{0} with stop, {1} with the end of the session, {2} before the first change, {3} jobs complete, {4:0.0} s without a stop" -f $did.stopped, $did.closed, $did.again, $did.done, $seconds)
    if ($stops) { Test-That 'at least one stop was in the middle of a job' ($did.stopped + $did.closed -gt 0) }
    Test-Volumes $t
}

# The engine of this session: the partmove.exe of -Bin whose parent is our helper. The object holds the process, so its number cannot
# become the number of another one. $null: it is not there exactly one time.
function Open-Process([int]$id) { $p = [Diagnostics.Process]::GetProcessById($id); [void]$p.Handle; $p }
function Get-Engine {
    $path = "$Bin\partmove.exe"
    $all = @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($script:s.HelperId)" | Where-Object {
        $_.ParentProcessId -eq $script:s.HelperId -and $_.ExecutablePath -and ($_.ExecutablePath -replace '^\\\\\?\\', '') -eq $path })
    if ($all.Count -ne 1) { return $null }
    $p = Open-Process $all[0].ProcessId
    if (($p.MainModule.FileName -replace '^\\\\\?\\', '') -ne $path -or [Math]::Abs(($p.StartTime - $all[0].CreationDate).TotalSeconds) -gt 1) { return $null }
    $p
}

# In the middle of a copy the engine dies ('kill') or the disk goes away ('detach'). Then the job continues.
function Test-Broken($t, [string]$how, [int]$rounds) {
    $w = New-Work $t @(20, 400, 20)                              # enough data in B, so the copy takes some time
    if (-not $w) { return }
    $middle = 0
    $random = New-Object Random
    foreach ($i in 1..$rounds) {
        $what = "$how $i"
        $script:hit = $false
        $script:wait = $random.Next(1, 6)
        $script:engine = $null
        $during = {
            param($e)
            if ($how -eq 'kill' -and -not $script:engine) { $script:engine = Get-Engine }      # it takes a moment, so before the copy
            if ($script:hit -or $e.phase -eq 'examine' -or -not $e.done) { return }
            if (--$script:wait -gt 0) { return }
            if ($how -eq 'kill') { if ($script:engine) { $script:hit = $true; $script:engine.Kill() } }
            else { $script:hit = $true; Set-Attached $t $false }
        }
        $e = Start-Allocate $w $during
        if ($how -eq 'detach' -and $script:hit) { Set-Attached $t $true }
        if ($e.event -eq 'done') { Add-Note $what 'The job was complete before it.' }
        else {
            Test-That "${what}: the job ends with an error" ($script:hit -and $e.event -eq 'error') (ConvertTo-Json $e -Compress -Depth 6)
            if (-not $script:hit) { return }
            if ((Read-Journal) -match '(?m)^inner=copy:') { $middle++ }
            if (Test-OurJournal $w) { $e = Resume-Work $w $what }
            else { Test-Work $w "$what before the first change: the files are correct"; continue }
        }
        if (-not (Test-Allocated $w $what $e)) { return }
    }
    Test-That "at least one $how was in the middle of a copy" ($middle -gt 0) "$middle of $rounds"
    Test-Volumes $t
}

# Two reasons to refuse an allocate before its first change.
function Test-Refused($t) {
    function Get-Table { @(Get-Parts $t | ForEach-Object { "$($_.Offset):$($_.Size):$($_.Type):$($_.Guid)" }) -join ' ' }
    $w = New-Work $t 20 'exFAT'
    if (-not $w) { return }
    $table = Get-Table
    $e = Start-Allocate $w $null
    $c = @($e.checks | Where-Object { $_.id -eq 'move_fs' -and $_.status -eq 'fail' }).Count
    Test-That 'an exFAT partition in the middle stops the plan' ($e.event -eq 'plan' -and -not $e.can_apply -and $c -eq 1) (ConvertTo-Json $e -Compress -Depth 6)
    Test-That 'nothing changed' ((Get-Table) -eq $table -and -not (Test-OurJournal $w))
    Test-Work $w 'the files are correct after the refused plan'

    if (-not (Test-Op 'format the middle with NTFS' $t 'format' (Find-Part $w 1) ([ordered]@{ fs = 'NTFS'; label = 'B'; full = $false }))) { return }
    $root = Get-Root $t (Find-Part $w 1)
    $w.files[$w.ids[1]] = New-Files $root 20
    $table = Get-Table
    $f = [IO.File]::Open("${root}data\open.txt", 'Create', 'ReadWrite', 'None')
    try { $e = Start-Allocate $w $null } finally { $f.Dispose() }
    Test-That 'an open file on the partition that must move stops the job' ($e.event -ne 'done') (ConvertTo-Json $e -Compress -Depth 6)
    Test-That 'the reason is the open file' ($e.event -eq 'error' -and $e.check -eq 'in_use')
    Test-That 'nothing changed' ((Get-Table) -eq $table -and -not (Test-OurJournal $w))
    if ($e.event -eq 'done') { return }
    Test-Work $w 'the files are correct after the refused job'
    [void](Test-Allocated $w 'the same job without the open file' (Start-Allocate $w $null))
}

# Programs that use the partition. An open file or an attached virtual disk stops the job. A program that only watches the volume loses it.
function Test-Users($t) {
    if ($t.kind -ne 'vhd') { throw 'Only a virtual disk of this run gets a second one inside.' }
    Add-VhdxType
    if (-not (New-Setup 'setup' $t 'gpt' 'NTFS' 'Used')) { return }
    $p = @(Get-Data $t)[0]
    $root = Get-Root $t $p
    $files = New-Files $root 10
    # format and delete run in the engine, setup in the helper
    $values = @{ format = [ordered]@{ fs = 'NTFS'; label = 'New'; full = $false }; delete = $null; setup = [ordered]@{ style = 'gpt'; fs = 'NTFS'; label = 'Again' } }
    $places = { param($op) if ($op -eq 'setup') { $null } else { @(Get-Data $t)[0] } }

    $f = [IO.File]::Open("${root}open.txt", 'Create', 'ReadWrite', 'None')
    try {
        $f.WriteByte(65); $f.Flush($true)
        foreach ($op in 'format', 'delete', 'setup') {
            $e = Invoke-Op $t $op (& $places $op) $values[$op]
            Test-That "an open file stops the $op" ((Test-Code $e 'locked') -and $e.message -like '*powershell.exe uses files*') (ConvertTo-Json $e -Compress -Depth 6)
            $f.WriteByte(66); $f.Flush($true)                    # the handle is still good
        }
    } finally { $f.Dispose() }
    Test-That 'the open file is complete' ([IO.File]::ReadAllText("${root}open.txt") -eq 'ABBB')

    # the root is proved to be on this virtual disk, so the second one is a file of it
    $inner = "$(Get-Root $t $p)inner.vhdx"
    [CqVhdx]::Create($inner, 64 * $MiB, 512)
    [CqVhdx]::Attach($inner, $true)
    try {
        foreach ($op in 'format', 'setup') {
            $e = Invoke-Op $t $op (& $places $op) $values[$op]
            Test-That "an attached virtual disk stops the $op" (Test-Code $e 'locked') (ConvertTo-Json $e -Compress -Depth 6)
        }
    } finally { try { [CqVhdx]::Attach($inner, $false) } catch { Test-That 'detach the second virtual disk' $false "$_" } }
    Test-Files 'the files are correct after the refused jobs' (Get-Root $t $p) $files

    foreach ($op in 'format', 'setup', 'delete') {
        $h = [CqVhdx]::Watch('\\.\' + (Get-Root $t @(Get-Data $t)[0]).Substring(0, 2))
        try { if (-not (Test-Op "$op while a program watches the volume" $t $op (& $places $op) $values[$op])) { return } } finally { $h.Dispose() }
        if ($op -ne 'delete') {
            $now = @(Get-Data $t)[0]
            Test-That "the $op made a new file system" ((Get-Vol $now).FileSystemLabel -eq $values[$op].label -and -not (Test-Path -LiteralPath "$(Get-Root $t $now)open.txt"))
        }
    }
    Test-That 'the partition is gone' (@(Get-Data $t).Count -eq 0)
}

# Formats one partition of a virtual disk of this run with another cluster size. The helper has no such choice.
function Set-Cluster($t, $part, [int]$bytes) {
    if ($t.kind -ne 'vhd') { throw 'Only a virtual disk of this run gets another cluster size.' }
    $root = Get-Root $t $part
    $v = @(Get-Volume -Partition $part -ErrorAction Stop)
    if ($v.Count -ne 1 -or "$($v[0].DriveLetter):\" -ne $root -or (Get-Root $t $part) -ne $root) { throw "The partition at $($part.Offset) has another volume." }
    # by the name of the volume: it is never the name of another one
    [void](Format-Volume -Path $v[0].Path -FileSystem NTFS -AllocationUnitSize $bytes -NewFileSystemLabel $v[0].FileSystemLabel -Force -Confirm:$false -ErrorAction Stop)
    $size = (Get-Vol $part).AllocationUnitSize
    Test-That "the partition at $($part.Offset) has clusters of $bytes bytes" ($size -eq $bytes) "$size"
}

function Test-Backup($t, [string]$file) {
    if (-not (New-Layout $t @(, @('Source', 500)))) { return }
    $p = @(Get-Data $t)[0]
    $files = New-Files (Get-Root $t $p) 60
    if (-not (Test-Op 'backup' $t 'backup' $p @{ file = $file })) { return }
    Test-That 'the image is there' (Test-Path -LiteralPath $file)
    $r = New-Plan 'backup' (Get-DiskRef (Get-Target $t)) (Get-PartRef $p) @{ file = $file }
    Test-That 'a backup does not replace a file' ($r.event -eq 'plan' -and -not $r.can_apply)
    Test-Files 'the source is correct after the backup' (Get-Root $t $p) $files
    [void](Test-Op 'format before the restore' $t 'format' $p ([ordered]@{ fs = 'NTFS'; label = 'Empty'; full = $false }))
    $p = @(Get-Data $t)[0]
    Test-That 'the files are gone' (-not (Test-Path "$(Get-Root $t $p)data"))
    [void](Test-Op 'restore over the partition' $t 'restore' $p ([ordered]@{ file = $file; offset = [uint64]$p.Offset }))
    $p = @(Get-Data $t)[0]
    Test-Files 'the files are back' (Get-Root $t $p) $files
    $at = [uint64]([Math]::Ceiling(($p.Offset + $p.Size) / $MiB) * $MiB)
    if (Test-Op 'restore to free space' $t 'restore' $null ([ordered]@{ file = $file; offset = $at })) {
        $two = @(Get-Data $t | Where-Object { $_.Offset -eq $at })
        Test-That 'the new partition is at its place' ($two.Count -eq 1)
        if ($two.Count -eq 1) {
            if (-not $two[0].DriveLetter) { [void](Test-Op 'letter for the restored partition' $t 'letter' $two[0] @{ letter = (Get-FreeLetter) }) }
            Test-Files 'the restored partition has the files' (Get-Root $t $two[0]) $files
        }
    }
}

function Test-Clone($source, $target) {
    if (-not (New-Layout $source @(@('System', 300), @('Data', 800)))) { return }
    if (-not (New-Layout $target @(, @('Old', 1000)))) { return }
    $p = @(Get-Data $source)[1]
    $files = New-Files (Get-Root $source $p) 80
    [void](New-Files (Get-Root $target @(Get-Data $target)[0]) 4)
    $e = Invoke-Op $source 'clone' $null ([ordered]@{ target = $null; grow = $false }) $null $target
    Test-That 'clone over a disk with partitions' ($e.event -eq 'done') (ConvertTo-Json $e -Compress -Depth 6)
    Test-Files 'the source is correct after the clone' (Get-Root $source $p) $files
    if ($e.event -ne 'done') { return }
    $c = @(Get-Data $target)
    Test-That 'the target has the partitions of the source' ($c.Count -eq 2 -and $c[1].Size -eq $p.Size)
    if ($c.Count -ne 2) { return }
    if (-not $c[1].DriveLetter) { [void](Test-Op 'letter on the clone' $target 'letter' $c[1] @{ letter = (Get-FreeLetter) }) }
    Test-Files 'the clone has the files' (Get-Root $target $c[1]) $files
}

# ---- the surface -------------------------------------------------------------------------------------------------------------------

function Add-ScanType {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

/* Finds the areas of a disk that do not read. It never writes. */
public sealed class CqScan {
    public long Done;                    /* all bytes before this place were asked for */
    public bool Complete;
    public string Why = "";
    public List<long[]> Bad = new List<long[]>();       /* start, end */
    readonly Func<long, int, int> read;  /* place, bytes: 0 or the Win32 error */
    readonly int most;
    CqScan(Func<long, int, int> r, int m) { read = r; most = m; }

    /* The disk is away: nothing after this error says something about the surface. */
    static bool Gone(int e) { return e == 1167 || e == 433 || e == 21 || e == 55 || e == 1617 || e == 6 || e == 2 || e == 31; }

    bool Range(long at, long end, int piece) {
        for (; at < end; at += piece) {
            int n = (int)Math.Min(piece, end - at), e = read(at, n);
            if (e == 0) continue;
            if (Gone(e)) { Why = "The disk went away at " + at + " (Win32 error " + e + ")."; return false; }
            if (piece > 4096) { if (!Range(at, at + n, piece > 65536 ? 65536 : 4096)) return false; continue; }
            if (Bad.Count > 0 && Bad[Bad.Count - 1][1] == at) Bad[Bad.Count - 1][1] = at + n;
            else if (Bad.Count == most) { Why = "The disk has more than " + most + " bad areas."; return false; }
            else Bad.Add(new[] { at, at + n });
        }
        return true;
    }
    public static CqScan Run(long size, int most, Func<long, int, int> read, Action<long> progress) {
        var s = new CqScan(read, most);
        const int block = 4194304;
        for (; s.Done < size; s.Done = Math.Min(size, s.Done + block)) {
            if (progress != null) progress(s.Done);
            if (!s.Range(s.Done, Math.Min(size, s.Done + block), block)) return s;
        }
        s.Complete = size > 0;
        return s;
    }
}

/* A disk that is open only to read, past the cache of Windows. */
public sealed class CqReader : IDisposable {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetFilePointerEx(Microsoft.Win32.SafeHandles.SafeFileHandle h, long at, IntPtr now, uint from);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool ReadFile(Microsoft.Win32.SafeHandles.SafeFileHandle h, IntPtr b, int n, out int got, IntPtr o);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr VirtualAlloc(IntPtr at, UIntPtr n, uint type, uint protect);
    [DllImport("kernel32.dll")]
    static extern bool VirtualFree(IntPtr at, UIntPtr n, uint type);
    readonly Microsoft.Win32.SafeHandles.SafeFileHandle h;
    readonly IntPtr b;
    public CqReader(int number) {
        h = CreateFileW("\\\\.\\PhysicalDrive" + number, 0x80000000, 3, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero);
        if (h.IsInvalid) throw new System.ComponentModel.Win32Exception();
        b = VirtualAlloc(IntPtr.Zero, (UIntPtr)4194304, 0x3000, 4);
        if (b == IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
    }
    public int Read(long at, int n) {
        int got;
        if (!SetFilePointerEx(h, at, IntPtr.Zero, 0) || !ReadFile(h, b, n, out got, IntPtr.Zero)) return Marshal.GetLastWin32Error();
        return got == n ? 0 : 38;
    }
    public Func<long, int, int> Reader { get { return Read; } }
    public void Dispose() { h.Dispose(); VirtualFree(b, UIntPtr.Zero, 0x8000); }
}
'@
}
function Open-Reader([int]$number) { New-Object CqReader $number }

# Reads all of a real disk. Only a complete read without an error permits an allocate (New-Work).
function Test-Surface($t) {
    $t.surface = 'it was not read to its end.'
    $d = Get-Target $t
    $r = Open-Reader $d.Number
    try {
        if ((Get-Target $t).Number -ne $d.Number) { throw 'The target got another number.' }
        $script:shown = [Diagnostics.Stopwatch]::StartNew()
        $s = [CqScan]::Run([long]$d.Size, 200, $r.Reader, [Action[long]] { param($at)
            if ($script:shown.Elapsed.TotalSeconds -ge 60) { $script:shown.Restart(); Write-Line ('surface: {0:0.0} %' -f (100.0 * $at / $d.Size)) } })
    } finally { $r.Dispose() }
    [void](Get-Target $t)                                        # still the same disk
    foreach ($b in $s.Bad) { Add-Note 'bad area' "from byte $($b[0]) to byte $($b[1]) ($($b[1] - $b[0]) bytes)" }
    Test-That 'the whole surface was read' $s.Complete "$($s.Done) of $($d.Size) bytes. $($s.Why)"
    $t.surface = if (-not $s.Complete) { "it was read only to byte $($s.Done)." } elseif ($s.Bad.Count) { "it has $($s.Bad.Count) bad areas." } else { 'clean' }
    Add-Note 'surface' $t.surface
}

# ---- the real disk -----------------------------------------------------------------------------------------------------------------

# The only place that accepts a real disk. After it, $t has the names that each later check compares.
function Confirm-RealDisk($t, [string]$expect, [bool]$raw, [string]$eraseNames = '', [int]$eraseFiles = -1, [bool]$unreadable = $false) {
    $d = Get-Target $t
    if (-not $d.Path -or -not $d.UniqueId) { throw 'The disk has no device path or no unique name.' }
    $t.path = $d.Path
    $t.unique = $d.UniqueId
    $t.confirmed = $true
    if ($d.IsOffline -or $d.IsReadOnly) { throw 'The disk is offline or read-only.' }
    if ([string]$d.PartitionStyle -eq 'RAW' -and -not $raw) { throw 'The disk has no table that Windows can read. It can hold an encrypted volume or a damaged table. Use -AllowRaw only when nobody needs its data.' }
    $want = @($expect -split ',' | Where-Object { $_ } | ForEach-Object { $_.Trim() })
    $have = @(Get-Parts $t)
    $names = @($have | ForEach-Object { "$($_.Offset):$($_.Size)" })
    if (($want -join ',') -ne ($names -join ',')) { throw "The disk has the partitions [$($names -join ',')], not [$($want -join ',')]." }
    foreach ($p in $have) {
        if ($p.Type -eq 'Reserved') { continue }
        $v = @(Get-Volume -Partition $p -ErrorAction Stop)
        if ($unreadable -and (-not $v.Count -or ($v.Count -eq 1 -and [string]$v[0].FileSystem -in '', 'RAW', 'Unknown'))) { continue }
        if ($v.Count -ne 1 -or -not $v[0].FileSystem -or $v[0].FileSystem -eq 'RAW' -or -not $p.DriveLetter) { throw "Partition $($p.PartitionNumber) has no readable volume with a letter, so nobody can prove that it is empty." }
        $names = @(Get-ChildItem -LiteralPath (Get-Root $t $p) -Force -ErrorAction Stop | Where-Object { $_.Name -notin 'System Volume Information', '$RECYCLE.BIN' })
        if (-not $names.Count) { continue }
        if (-not $eraseNames -or $have.Count -ne 1) { throw "Partition $($p.PartitionNumber) holds files." }
        $listed = @($eraseNames -split '\|' | Sort-Object) -join '|'
        $found = @($names | ForEach-Object { $_.Name } | Sort-Object) -join '|'
        $files = @($names | ForEach-Object { if ($_.PSIsContainer) { Get-ChildItem -LiteralPath $_.FullName -Recurse -Force -File -ErrorAction Stop } else { $_ } }).Count
        if ($listed -cne $found -or $files -ne $eraseFiles) { throw "Partition $($p.PartitionNumber) holds other files than the list: [$found], $files files." }
    }
}

# ---- virtual disks -----------------------------------------------------------------------------------------------------------------

function Invoke-Diskpart([string[]]$lines) {
    foreach ($l in $lines) { if ($l -match 'vdisk file=' -and -not $l.Contains("`"$Run\")) { throw "diskpart gets only files of this run: $l" } }
    $f = "$Run\diskpart-$([guid]::NewGuid().ToString('N')).txt"
    [IO.File]::WriteAllLines($f, $lines, [Text.Encoding]::Default)
    $i = New-Object Diagnostics.ProcessStartInfo "$env:SystemRoot\System32\diskpart.exe", "/s `"$f`""
    $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardOutput = $true
    $p = [Diagnostics.Process]::Start($i)
    $text = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    Remove-Item -LiteralPath $f
    Write-Line ("diskpart: exit {0}: {1}" -f $p.ExitCode, ($lines -join ' | '))
    if ($p.ExitCode) { Write-Line $text; throw "diskpart failed with the code $($p.ExitCode)." }
}
# The functions of Windows for virtual disks. Each one gets the path of a file, never the number of a disk. diskpart is the second way:
# its "detach" takes about 37 seconds for each disk.
function Add-VhdxType {
    if ('CqVhdx' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class CqVhdx {
    [StructLayout(LayoutKind.Sequential)] struct Type { public int Device; public Guid Vendor; }
    [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)]
    static extern int CreateVirtualDisk(ref Type t, string path, int access, IntPtr sd, int flags, int provider, byte[] p, IntPtr o, out SafeFileHandle h);
    [DllImport("virtdisk.dll", CharSet = CharSet.Unicode)]
    static extern int OpenVirtualDisk(ref Type t, string path, int access, int flags, IntPtr p, out SafeFileHandle h);
    [DllImport("virtdisk.dll")]
    static extern int AttachVirtualDisk(SafeFileHandle h, IntPtr sd, int flags, int provider, IntPtr p, IntPtr o);
    [DllImport("virtdisk.dll")]
    static extern int DetachVirtualDisk(SafeFileHandle h, int flags, int provider);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateFileW(string path, uint access, uint share, IntPtr sd, uint how, uint flags, IntPtr template);
    /* A read-only handle of a volume, as a search program keeps it: FSCTL_LOCK_VOLUME fails while it is open. */
    public static SafeFileHandle Watch(string volume) {
        var h = CreateFileW(volume, 0x80000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h.IsInvalid) throw new System.ComponentModel.Win32Exception();
        return h;
    }
    static Type Kind() { return new Type { Device = 3, Vendor = new Guid("EC984AEC-A0F9-47e9-901F-71415A66345B") }; }      /* VHDX, Microsoft */
    static void Good(int e) { if (e != 0) throw new System.ComponentModel.Win32Exception(e); }
    public static void Create(string path, long size, int sector) {
        var p = new byte[184];                                   /* CREATE_VIRTUAL_DISK_PARAMETERS, version 2, on a 64-bit Windows */
        BitConverter.GetBytes(2).CopyTo(p, 0);
        BitConverter.GetBytes(size).CopyTo(p, 24);
        BitConverter.GetBytes(sector).CopyTo(p, 36);             /* logical sectors */
        BitConverter.GetBytes(4096).CopyTo(p, 40);               /* physical sectors */
        var t = Kind();
        SafeFileHandle h;
        Good(CreateVirtualDisk(ref t, path, 0, IntPtr.Zero, 0, 0, p, IntPtr.Zero, out h));
        h.Dispose();
    }
    public static void Attach(string path, bool on) {
        var t = Kind();
        SafeFileHandle h;
        Good(OpenVirtualDisk(ref t, path, on ? 0x00030000 : 0x00040000, 0, IntPtr.Zero, out h));       /* attach (read and write), or detach */
        using (h) Good(on ? AttachVirtualDisk(h, IntPtr.Zero, 4, 0, IntPtr.Zero, IntPtr.Zero)          /* 4: it stays after this handle */
                          : DetachVirtualDisk(h, 0, 0));
    }
}
'@
}
function Test-OwnFile([string]$file) { if (-not $file.StartsWith($Run + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "The file $file isn't of this run." } }
# diskpart always takes sectors of 512 bytes, so it cannot make the disk with 4096.
function New-VhdFile($t, [int]$sector) { Test-OwnFile $t.file; Add-VhdxType; [CqVhdx]::Create($t.file, [long]$t.size, $sector) }
function Set-Attached($t, [bool]$on) {
    Test-OwnFile $t.file
    $word = if ($on) { 'attach' } else { 'detach' }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    try { Add-VhdxType; [CqVhdx]::Attach($t.file, $on); Write-Line ('{0} {1}: {2:0.0} s' -f $word, $t.file, $clock.Elapsed.TotalSeconds) } catch {
        Write-Line "$word with the functions of Windows failed ($_), so diskpart does it"
        Invoke-Diskpart @("select vdisk file=`"$($t.file)`"", "$word vdisk")
    }
    foreach ($i in 1..60) {
        $there = @(Get-Disk | Where-Object { $_.Location -eq $t.file }).Count -eq 1
        if ($there -eq $on) { return }
        Start-Sleep -Milliseconds 250
    }
    throw "Windows didn't $word the disk."
}

# A case can end with its disk already away (swap, or a failed detach), and diskpart gives an error for such a disk.
function Remove-Attached($list) {
    foreach ($t in @($list)) {
        try { if (@(Get-Disk | Where-Object { $_.Location -eq $t.file }).Count) { Set-Attached $t $false } } catch { Test-That "detach $($t.file)" $false "$_" }
    }
}

$plan = [ordered]@{ gpt = @(2048); mbr = @(2048); blank = @(2048); system = @(); swap = @(2048, 2048, 2048); allocate = @(4096); backup = @(2048); clone = @(2048, 3072)
    kill = @(4096); detach = @(4096); refused = @(4096); cluster64 = @(4096); sector4k = @(4096); users = @(2048); full = @(512) }
# The letters of one PC are not enough for all disks at the same time. No round needs more than 12 of them.
$rounds = @('gpt', 'mbr', 'blank', 'system', 'swap', 'backup'), @('allocate', 'clone', 'refused', 'users', 'full'), @('kill', 'detach', 'cluster64', 'sector4k')
# These disks have no serial number, and the helper refuses two blank disks with the same size. So each one has its own size, except in "swap".
function New-VhdTarget([string]$case, [int]$i) {
    $more = 4 * [Array]::IndexOf(@($plan.Keys), $case) + $(if ($case -eq 'swap') { 0 } else { $i })
    @{ kind = 'vhd'; file = "$Run\$case$i.vhdx"; size = [uint64]($plan[$case][$i] + $more) * $MiB }
}

function Invoke-Case([string]$case, [scriptblock]$code) {
    $script:caseName = $case
    if ($script:lost) { Test-That 'the case ran' $false $script:lost; return }
    try {
        $r = Open-Session
        Test-That 'the session starts with all operations' (@('format', 'label', 'letter', 'create', 'delete', 'resize', 'setup', 'allocate', 'clone', 'backup', 'restore' | Where-Object { $r.ops -notcontains $_ }).Count -eq 0) "$($r.engine): $($r.ops -join ' ')"
        & $code
    } catch { Test-That 'the case ran to its end' $false "$_ $($_.ScriptStackTrace)" }
    try { Close-Session } catch { Test-That 'the session closes' $false "$_" }
}

if ($Worker) {
    $script:logFile = "$Run\$Worker.log"
    $t = @(for ($i = 0; $i -lt $plan[$Worker].Count; $i++) { New-VhdTarget $Worker $i })
    Invoke-Case $Worker {
        switch ($Worker) {
            'gpt' { Test-Style $t[0] 'gpt' }
            'mbr' { Test-Style $t[0] 'mbr' }
            'blank' { Test-Blank $t[0] }
            'system' { Test-System }
            'swap' { Test-Swap $t }
            'allocate' { Test-Allocate $t[0] $Stops 40 }
            'backup' { Test-Backup $t[0] "$Run\backup.pmimg" }
            'clone' { Test-Clone $t[0] $t[1] }
            'kill' { Test-Broken $t[0] 'kill' 4 }
            'detach' { Test-Broken $t[0] 'detach' 3 }
            'refused' { Test-Refused $t[0] }
            'users' { Test-Users $t[0] }
            'full' { Test-Full $t[0] }
            'cluster64' { Test-Allocate $t[0] ([Math]::Min($Stops, 3)) 40 65536 }
            'sector4k' {
                $size = (Get-Target $t[0]).LogicalSectorSize
                Test-That 'the disk has sectors of 4096 bytes' ($size -eq 4096) "$size"
                Test-Allocate $t[0] ([Math]::Min($Stops, 3)) 40
            }
        }
    }
    Save-Results "$Run\$Worker.json"
    exit 0
}

# ---- the run -----------------------------------------------------------------------------------------------------------------------

function Complete-Run([int]$code) {
    Save-Results $Out
    $bad = @($script:results | Where-Object { $_.ok -eq $false }).Count
    "{0} checks, {1} failed. {2}" -f @($script:results | Where-Object { $null -ne $_.ok }).Count, $bad, $Out
    exit $(if ($code) { $code } elseif ($bad) { 1 } else { 0 })
}
function Stop-Run([string]$why) { Test-That 'the test can run' $false $why; Complete-Run 2 }

foreach ($f in $Out, $Log) { [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($f)) }
[IO.File]::WriteAllText($Log, '', $utf8)
foreach ($f in 'ConquerorAdmin.exe', 'partmove.exe', 'ssdclone.exe') { if (-not (Test-Path -LiteralPath "$Bin\$f")) { Stop-Run "$f isn't in $Bin." } }

if ($CheckSession) {
    $script:caseName = 'session'
    [void](Open-Session)
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'status' })
    $r = Receive-Event $script:id 30
    Test-That 'status answers' ($r.event -eq 'status')
    $script:id++
    Send-Request ([ordered]@{ v = 1; id = $script:id; req = 'apply'; plan = 1; force = $true })
    Test-That 'a request that is not valid gets an error' (Test-Code (Receive-Event $script:id 30) 'protocol')
    $names = [CqDisk]::Names((Get-Disk | Select-Object -First 1).Number)
    Test-That 'the names of a disk can be read' ($names.Count -eq 2 -and $names[1].Length -gt 0)
    Close-Session
    Complete-Run 0
}

$me = New-Object Security.Principal.WindowsPrincipal ([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Stop-Run 'Start this script as an administrator.' }
$Run = Join-Path ([IO.Path]::GetFullPath($env:TEMP)) ('Conqueror-disks-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
$Run = (New-Item -ItemType Directory -Path $Run).FullName
$hadJournal = Test-Path -LiteralPath $journal

# A journal that this run left: only when it is of a disk of this run. A journal of the user stays.
function Clear-Journal {
    if ($hadJournal -or -not (Test-Path -LiteralPath $journal)) { return }
    $guids = @(Get-ChildItem -LiteralPath $Run -Filter *.guid | ForEach-Object { [IO.File]::ReadAllText($_.FullName).Trim() })
    $text = Read-Journal
    if ($text -match '(?m)^disk_guid=(\S+)' -and $guids -contains $Matches[1].Trim('{}').ToLowerInvariant()) {
        Copy-Item -LiteralPath $journal "$Log.journal"
        Remove-Item -LiteralPath $journal
        Add-Note 'journal' "A job of this run did not end. Its journal is now $Log.journal."
    }
}

if ($RealDisk) {
    if (-not $Serial -or -not $Size -or -not $Model) { Stop-Run '-RealDisk needs -Serial, -Size and -Model.' }
    $t = @{ kind = 'real'; serial = $Serial; model = $Model; size = $Size }
    try {
        Confirm-RealDisk $t $ExpectPartitions $AllowRaw $EraseNames $EraseFiles $AllowUnreadable
    } catch { Remove-Item -LiteralPath $Run -Recurse; Stop-Run "$_" }
    try {
        Add-ScanType
        $on = { param($c) $Only -eq '.' -or $c -match "^(?:$Only)$" }
        if ($SurfaceClean) { $t.surface = 'clean' } else { Invoke-Case 'real surface' { Test-Surface $t } }
        if (& $on 'gpt') { Invoke-Case 'real gpt' { Test-Style $t 'gpt' } }
        if (& $on 'mbr') { Invoke-Case 'real mbr' { Test-Style $t 'mbr' } }
        if (& $on 'backup') { Invoke-Case 'real backup' { Test-Backup $t "$Run\backup.pmimg" } }
        if (& $on 'allocate') { Invoke-Case 'real allocate' { Test-Allocate $t ([Math]::Min($Stops, 5)) 30 } }
        Invoke-Case 'real end' { [void](Test-Op 'setup at the end' $t 'setup' $null ([ordered]@{ style = 'gpt'; fs = 'NTFS'; label = 'Tested' })) }
    } finally {
        $script:caseName = 'main'
        Clear-Journal
        Remove-Item -LiteralPath $Run -Recurse -Force
    }
    Complete-Run 0
}

# A helper that still stops a job works with a file of this run.
function Wait-Helpers {
    foreach ($i in 1..120) { if (-not @(Get-Process ConquerorAdmin, partmove, ssdclone -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Bin, [StringComparison]::OrdinalIgnoreCase) }).Count) { break }; Start-Sleep 1 }
}

$cases = @($plan.Keys | Where-Object { $_ -match "^(?:$Only)$" -or $Only -eq '.' })
$made = New-Object Collections.ArrayList
$jobs = @()
try {
    if (((New-Object IO.DriveInfo $Run.Substring(0, 1)).AvailableFreeSpace) -lt 10GB) { throw 'The drive of %TEMP% has less than 10 GB free.' }
    foreach ($round in $rounds) {
        $wave = @($cases | Where-Object { $round -contains $_ })
        if (-not $wave.Count) { continue }
        $skip = @()
        $made.Clear()
        $script:caseName = 'main'
        foreach ($c in $wave) {
            for ($i = 0; $i -lt $plan[$c].Count; $i++) {
                $t = New-VhdTarget $c $i
                try { New-VhdFile $t $(if ($c -eq 'sector4k') { 4096 } else { 512 }) } catch {
                    if ($c -ne 'sector4k') { throw }
                    $script:caseName = $c; Add-Note 'sectors of 4096 bytes' "Windows did not make such a disk: $_"; $script:caseName = 'main'; $skip += $c; continue
                }
                [void]$made.Add($t)
                Set-Attached $t $true
                [void](Get-Target $t)
            }
        }
        $jobs = @()
        foreach ($c in $wave | Where-Object { $skip -notcontains $_ }) {
            $i = New-Object Diagnostics.ProcessStartInfo "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe"
            $i.Arguments = "-NoProfile -NonInteractive -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Bin `"$Bin`" -Out `"$Out`" -Worker $c -Run `"$Run`" -Stops $Stops -Minutes $Minutes"
            $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.RedirectStandardError = $true
            $p = [Diagnostics.Process]::Start($i)
            $jobs += @{ name = $c; p = $p; err = $p.StandardError.ReadToEndAsync() }
        }
        $until = (Get-Date).AddMinutes($Minutes)
        foreach ($j in $jobs) {
            $left = [int][Math]::Max(1000, ($until - (Get-Date)).TotalMilliseconds)
            $script:caseName = $j.name
            if (-not $j.p.WaitForExit($left)) {
                $j.p.Kill()          # only our own PowerShell: the helper sees the end of its pipe and stops the job at a safe place
                Test-That 'the case ends in time' $false
            }
            if (Test-Path -LiteralPath "$Run\$($j.name).json") {
                foreach ($r in @(Get-Content -LiteralPath "$Run\$($j.name).json" -Raw -Encoding UTF8 | ConvertFrom-Json)) { foreach ($x in @($r)) { [void]$script:results.Add($x) } }
            } else { Test-That 'the case gives a result' $false $j.err.Result }
        }
        Wait-Helpers
        Clear-Journal                                            # a case that failed must not stop the next ones
        Remove-Attached $made
    }
} catch { $script:caseName = 'main'; Test-That 'the run' $false "$_ $($_.ScriptStackTrace)" }
finally {
    $script:caseName = 'main'
    foreach ($j in $jobs) { if (-not $j.p.HasExited) { $j.p.Kill() } }
    Wait-Helpers
    try { Clear-Journal } catch { Test-That 'the journal of this run is gone' $false "$_" }
    Remove-Attached $made
    foreach ($f in Get-ChildItem -LiteralPath $Run -Filter *.log) { [IO.File]::AppendAllText($Log, [IO.File]::ReadAllText($f.FullName), $utf8) }
    foreach ($i in 1..10) { try { Remove-Item -LiteralPath $Run -Recurse -Force; break } catch { Start-Sleep 1 } }
    Test-That 'the virtual disks and the folder are gone' (-not (Test-Path -LiteralPath $Run) -and @(Get-Disk | Where-Object { $_.Location -like "$Run\*" }).Count -eq 0)
}
Complete-Run 0
