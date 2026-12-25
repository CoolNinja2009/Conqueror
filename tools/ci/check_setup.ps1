<#
check_setup.ps1: installs a setup program into a temporary folder, compares its files and versions, and removes it.

    tools\ci\check_setup.ps1 -Setup <setup.exe> -Version 0.2.1 [-DiskWrites]

It is for a runner of GitHub. It stops when the account has Conqueror installed. The build only warns when a part is missing
(the player, the cleaner), so this script is the place that finds it. Without -DiskWrites, a program that writes to disks is a fault.
#>
param([Parameter(Mandatory)][string]$Setup, [Parameter(Mandatory)][string]$Version, [switch]$DiskWrites)
$ErrorActionPreference = 'Stop'
$need = 'Conqueror.exe', 'ConquerorAdmin.exe', 'ConquerorArc.exe', 'ConquerorDisk.exe', 'ConquerorDoc.exe', 'ConquerorInstant.exe',
    'ConquerorOpen.exe', 'ConquerorPlayer.exe', 'ConquerorRemote.exe', 'ConquerorSeeds.exe', 'ConquerorVLC.exe',
    "ConquerorDialog-$Version.dll", "ConquerorDialog32-$Version.dll", '7z.dll', 'ffmpeg.exe', 'ffprobe.exe', 'libmpv-2.dll',
    'pdfium.dll', 'ravager.exe', 'rg.exe', 'vcruntime140.dll'
$never = @('ConquerorContext.exe', 'ffplay.exe')
$writers = 'ConquerorDiskWrite.exe', 'partmove.exe', 'ssdclone.exe'
if ($DiskWrites) { $need += $writers } else { $never += $writers }
# These programs have the version data of src/version.rc.in
$same = $need | Where-Object { $_ -like 'Conqueror*.exe' -and $_ -notlike 'ConquerorDisk*' }

$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror'
if (Test-Path $key) { throw 'Conqueror is installed for this account. Use a different account.' }
$Setup = (Resolve-Path -LiteralPath $Setup).Path
$faults = @()
$got = "$((Get-Item -LiteralPath $Setup).VersionInfo.ProductVersion)".Trim()
if ($got -ne $Version) { $faults += "The setup program has the version '$got'" }

$app = Join-Path ([IO.Path]::GetTempPath()) "Conqueror-check-$([guid]::NewGuid())"
$p = Start-Process -FilePath $Setup -ArgumentList "/S /D=$app" -PassThru -Wait
if ($p.ExitCode) { throw "Setup ended with $($p.ExitCode)" }
try {
    $files = @(Get-ChildItem -LiteralPath $app -Recurse -File -Force)
    foreach ($name in $need) { if ($files.Name -notcontains $name) { $faults += "$name is missing" } }
    foreach ($name in $never) { if ($files.Name -contains $name) { $faults += "$name must not be in this setup program" } }
    foreach ($file in $files | Where-Object { $same -contains $_.Name }) {
        $got = "$($file.VersionInfo.ProductVersion)".Trim()
        if ($got -ne $Version) { $faults += "$($file.Name) has the version '$got'" }
    }
    $got = (Get-ItemProperty $key).DisplayVersion
    if ($got -ne $Version) { $faults += "Installed apps shows the version '$got'" }
} finally {
    # _?= keeps the uninstaller in its folder, so -Wait waits for the end
    $p = Start-Process -FilePath (Join-Path $app 'Uninstall Conqueror.exe') -ArgumentList "/S _?=$app" -PassThru -Wait
}
if ($p.ExitCode) { $faults += "The uninstaller ended with $($p.ExitCode)" }
if (Test-Path $key) { $faults += 'The uninstaller left its registry key' }
Remove-Item -LiteralPath $app -Recurse -Force -ErrorAction SilentlyContinue
if ($faults) { $faults | ForEach-Object { "FAIL $_" }; throw "$($faults.Count) faults in the setup program, expected version $Version" }
"The setup program has the version $Version, the $($need.Count) expected files, and none of: $($never -join ', ')"
