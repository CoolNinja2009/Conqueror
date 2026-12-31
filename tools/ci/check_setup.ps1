<#
check_setup.ps1: installs a setup program into a temporary folder, compares its files and versions, and removes it.
With -Portable, it extracts the portable ZIP and does the same checks. That changes nothing on the PC.

    tools\ci\check_setup.ps1 -Setup <setup.exe> -Version 0.2.1 [-Release 0.2.1-beta] [-DiskWrites]
    tools\ci\check_setup.ps1 -Portable <portable.zip> -Version 0.2.1 [-Release 0.2.1-beta] [-DiskWrites]

-Setup is for a runner of GitHub. It stops when the account has Conqueror installed. The build only warns when a part is missing
(the player, the cleaner), so this script is the place that finds it. Without -DiskWrites, a program that writes to disks is a fault.
-Release is the name of a test release. The version data of the programs has numbers only, so it stays -Version.
#>
param([Parameter(Mandatory, ParameterSetName = 'Setup')][string]$Setup, [Parameter(Mandatory, ParameterSetName = 'Portable')][string]$Portable,
    [Parameter(Mandatory)][string]$Version, [string]$Release = '', [switch]$DiskWrites)
$ErrorActionPreference = 'Stop'
if (-not $Release) { $Release = $Version }
$need = 'Conqueror.exe', 'ConquerorAdmin.exe', 'ConquerorArc.exe', 'ConquerorDisk.exe', 'ConquerorDoc.exe', 'ConquerorInstant.exe',
    'ConquerorOpen.exe', 'ConquerorPlayer.exe', 'ConquerorRemote.exe', 'ConquerorSeeds.exe', 'ConquerorVLC.exe',
    "ConquerorDialog-$Release.dll", "ConquerorDialog32-$Release.dll", '7z.dll',
    'pdfium.dll', 'ravager.exe', 'rg.exe', 'vcruntime140.dll'
$never = @('ConquerorContext.exe', 'ffplay.exe')
# An installed Conqueror downloads these, and the portable ZIP has them
$media = 'ffmpeg.exe', 'ffprobe.exe', 'avcodec-62.dll', 'libmpv-2.dll'
if ($Portable) { $need += $media } else { $never += $media }
$writers = 'ConquerorDiskWrite.exe', 'partmove.exe', 'ssdclone.exe'
if ($DiskWrites) { $need += $writers } else { $never += $writers }
# These programs have the version data of src/version.rc.in
$same = $need | Where-Object { $_ -like 'Conqueror*.exe' -and $_ -notlike 'ConquerorDisk*' }

function Find-Fault([string]$folder) {
    $files = @(Get-ChildItem -LiteralPath $folder -Recurse -File -Force)
    foreach ($name in $need) { if ($files.Name -notcontains $name) { "$name is missing" } }
    foreach ($name in $never) { if ($files.Name -contains $name) { "$name must not be in this package" } }
    foreach ($file in $files | Where-Object { $same -contains $_.Name }) {
        $got = "$($file.VersionInfo.ProductVersion)".Trim()
        if ($got -ne $Version) { "$($file.Name) has the version '$got'" }
    }
}

if ($Portable) {
    $temp = Join-Path ([IO.Path]::GetTempPath()) "Conqueror-check-$([guid]::NewGuid())"
    $null = New-Item -ItemType Directory -Path $temp
    try {
        Add-Type -AssemblyName System.IO.Compression.FileSystem      # the ZIP code of .NET, not the one that made the file
        [IO.Compression.ZipFile]::ExtractToDirectory((Resolve-Path -LiteralPath $Portable).Path, $temp)
        $faults = @()
        $top = @(Get-ChildItem -LiteralPath $temp -Force)
        if ($top.Count -ne 1 -or $top[0].Name -ne 'Conqueror') { $faults += "The ZIP must have the one folder Conqueror, not: $($top.Name -join ', ')" }
        $app = Join-Path $temp 'Conqueror'
        $faults += @(Find-Fault $app)
        # Programs that Conqueror starts must be in its own folder
        foreach ($name in @($need) + 'Conqueror.portable') {
            if ($name -in 'ffmpeg.exe', 'ffprobe.exe', 'avcodec-62.dll') { $name = "ffmpeg\$name" }
            if ($name -eq 'libmpv-2.dll') { $name = "mpv\$name" }
            if (-not (Test-Path -LiteralPath (Join-Path $app $name) -PathType Leaf)) { $faults += "$name is not next to Conqueror.exe" }
        }
        foreach ($name in 'ConquerorData', 'goz', 'player') { if (Test-Path -LiteralPath (Join-Path $app $name)) { $faults += "The folder $name must not be in the ZIP" } }
        $got = "$(& (Join-Path $app 'Conqueror.exe') --version | Out-String)".Trim()
        if ($got -ne "Conqueror $Release") { $faults += "Conqueror.exe --version gives '$got'" }
    } finally { Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue }
    if ($faults) { $faults | ForEach-Object { "FAIL $_" }; throw "$($faults.Count) faults in the portable ZIP, expected version $Version" }
    "The portable ZIP has the version $Release, the $($need.Count) expected files, and none of: $($never -join ', ')"
    return
}

# Setup starts the helper of Conqueror, which goes on. Start-Process -Wait waits for it too, so this waits for the one program only.
function Start-AndWait([string]$file, [string]$arguments) {
    $p = Start-Process -FilePath $file -ArgumentList $arguments -PassThru
    $null = $p.Handle          # without it, Windows PowerShell gives no exit code
    if (-not $p.WaitForExit(300000)) { throw "$file did not end in 5 minutes" }
    $p
}
$key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror'
if (Test-Path $key) { throw 'Conqueror is installed for this account. Use a different account.' }
$Setup = (Resolve-Path -LiteralPath $Setup).Path
$faults = @()
$got = "$((Get-Item -LiteralPath $Setup).VersionInfo.ProductVersion)".Trim()
if ($got -ne $Version) { $faults += "The setup program has the version '$got'" }

$size = (Get-Item -LiteralPath $Setup).Length / 1MB
if ($size -ge 40) { $faults += "The setup program has $([math]::Round($size, 1)) MB. The limit is 40 MB." }

$app = Join-Path ([IO.Path]::GetTempPath()) "Conqueror-check-$([guid]::NewGuid())"
$p = Start-AndWait $Setup "/S /NOMEDIA /D=$app"       # without the download, which would add files during the check
if ($p.ExitCode) { throw "Setup ended with $($p.ExitCode)" }
try {
    $faults += @(Find-Fault $app)
    $got = (Get-ItemProperty $key).DisplayVersion
    if ($got -ne $Release) { $faults += "Installed apps shows the version '$got'" }
} finally {
    # _?= keeps the uninstaller in its folder, so the wait is for the end
    $p = Start-AndWait (Join-Path $app 'Uninstall Conqueror.exe') "/S _?=$app"
}
if ($p.ExitCode) { $faults += "The uninstaller ended with $($p.ExitCode)" }
if (Test-Path $key) { $faults += 'The uninstaller left its registry key' }
Remove-Item -LiteralPath $app -Recurse -Force -ErrorAction SilentlyContinue
if ($faults) { $faults | ForEach-Object { "FAIL $_" }; throw "$($faults.Count) faults in the setup program, expected version $Version" }
"The setup program has the version $Release, the $($need.Count) expected files, and none of: $($never -join ', ')"
