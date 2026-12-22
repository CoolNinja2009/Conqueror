# prepare.ps1: the one-time setup before the unattended Linux build (docs/plans/m21-linux-port.md).
# It asks for the password of the VM: ssh and sudo read it, this script does not see it.
param([Parameter(Mandatory)][string]$User, [string]$Vm = 'Arch', [int]$Port = 2222,
      [int]$DiskGB = 0)      # -DiskGB 60: makes the disk of the VM larger before the snapshot
$ErrorActionPreference = 'Stop'
if ($User -cne $User.ToLowerInvariant()) { $User = $User.ToLowerInvariant(); Write-Host "Linux user names have small letters. Using $User." }
$box = Join-Path $env:ProgramFiles 'Oracle\VirtualBox\VBoxManage.exe'
$ssh = Join-Path $env:USERPROFILE '.ssh'
$key = Join-Path $ssh 'id_ed25519'
$config = Join-Path $ssh 'config'
$setup = Join-Path $PSScriptRoot 'vm_setup.sh'
if (!(Test-Path -LiteralPath "$key.pub")) { throw "There is no SSH key. Run ssh-keygen -t ed25519 first." }

function Test-Running { [bool]((& $box list runningvms) -match ('^"' + [regex]::Escape($Vm) + '"')) }
function Wait-Ssh([int]$Seconds) {
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) {
        $c = New-Object Net.Sockets.TcpClient
        try {      # VirtualBox accepts the connection before the VM is ready, so wait for the greeting of sshd
            $c.Connect('127.0.0.1', $Port)
            $c.ReceiveTimeout = 4000
            $b = New-Object byte[] 4
            if ($c.GetStream().Read($b, 0, 4) -gt 0) { return }
        } catch { } finally { $c.Close() }
        Start-Sleep 3
    }
    throw "The VM did not answer on port $Port."
}

if ($DiskGB) {
    if (Test-Running) { throw 'Shut down the VM first. Its disk can change only when it is off.' }
    $disk = (& $box showvminfo $Vm --machinereadable | Select-String '="(.*\.vdi)"' | Select-Object -First 1).Matches[0].Groups[1].Value.Replace('\\', '\')
    $now = [int](& $box showmediuminfo disk $disk | Select-String '^Capacity:\s+(\d+)').Matches[0].Groups[1].Value
    if ($now -lt $DiskGB * 1024) {
        if ((& $box snapshot $Vm list --machinereadable) -match '^SnapshotName') { throw 'The VM has a snapshot, so VirtualBox cannot make its disk larger. Run the script without -DiskGB.' }
        & $box modifymedium disk $disk --resize ($DiskGB * 1024)
        if ($LASTEXITCODE) { throw 'VirtualBox did not make the disk larger.' }
    }
}
if (!(Test-Running)) {
    if (!((& $box snapshot $Vm list --machinereadable) -match '="before-linux-port"')) {
        & $box snapshot $Vm take before-linux-port
        if ($LASTEXITCODE) { throw 'VirtualBox did not make the snapshot.' }
    }
    & $box startvm $Vm --type headless
    if ($LASTEXITCODE) { throw 'VirtualBox did not start the VM.' }
} else { Write-Warning 'The VM runs already, so this script makes no snapshot.' }
Wait-Ssh 180

ssh -o BatchMode=yes -p $Port "$User@127.0.0.1" true
if ($LASTEXITCODE) {      # the key is not in the VM yet
Write-Host "`nType the password of $User in the VM when ssh asks for it."
$public = (Get-Content -LiteralPath "$key.pub" -Raw).Trim()
ssh -p $Port "$User@127.0.0.1" "umask 077; mkdir -p ~/.ssh; grep -qxF '$public' ~/.ssh/authorized_keys 2>/dev/null || echo '$public' >> ~/.ssh/authorized_keys"
if ($LASTEXITCODE) { throw 'The login did not work. Check the user name and the password.' }
}

$text = if (Test-Path -LiteralPath $config) { [IO.File]::ReadAllText($config) } else { '' }
if ($text -notmatch '(?m)^\s*Host\s+conqueror-arch\s*$') {
    [IO.File]::AppendAllText($config, "`nHost conqueror-arch`n    HostName 127.0.0.1`n    Port $Port`n    User $User`n    IdentityFile ~/.ssh/id_ed25519`n    IdentitiesOnly yes`n")
}
ssh -o BatchMode=yes conqueror-arch true
if ($LASTEXITCODE) { throw 'The key login did not work. Does the key have a passphrase, or does ~/.ssh/config have an old conqueror-arch entry?' }

$copy = [IO.Path]::GetTempFileName()      # the file can have Windows line ends in this folder
[IO.File]::WriteAllText($copy, [IO.File]::ReadAllText($setup).Replace("`r`n", "`n"))
scp -q $copy conqueror-arch:conqueror-setup.sh
Remove-Item -LiteralPath $copy
if ($LASTEXITCODE) { throw 'The setup script did not get to the VM.' }
Write-Host "`nType the sudo password when the VM asks for it. The downloads can be long."
ssh -t conqueror-arch 'bash ~/conqueror-setup.sh; code=$?; rm -f ~/conqueror-setup.sh; exit $code'
if ($LASTEXITCODE -eq 1) { throw 'The setup in the VM stopped. Read the messages above, then run this script again.' }
Start-Sleep 15
Wait-Ssh 240
# no double quotes in here: Windows PowerShell removes them from a command for another program
ssh -o BatchMode=yes conqueror-arch 'bad=0; for t in gcc cmake ninja cargo go podman Xvfb ffmpeg; do command -v $t >/dev/null || { echo Missing: $t; bad=1; }; done; df -h ~ | tail -1; exit $bad'
if ($LASTEXITCODE) { throw 'The setup is not complete. Read the messages above, then run this script again.' }
Write-Host "`nReady. You can start the run now." -ForegroundColor Green
