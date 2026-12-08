# test_installer.ps1: smoke-tests a BareSplorer setup exe, then removes it again.
#
#   powershell -ExecutionPolicy Bypass -File tools\test_installer.ps1 -Setup <setup.exe>
#
# Installs silently into %TEMP%\BareSplorer-setup-test\app (/S /D=...), checks the app files, the
# HKCU Uninstall key and the Start menu shortcut, then uninstalls silently (/S) and checks they are
# all gone. Refuses to run while HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\BareSplorer
# exists, so a real install is never touched. Exits 0 when every check passes.
param([Parameter(Mandatory = $true)][string]$Setup)

$ErrorActionPreference = 'Stop'

$uninstKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\BareSplorer'
$appKey = 'HKCU:\Software\BareSplorer'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'BareSplorer.lnk'
$root = Join-Path $env:TEMP 'BareSplorer-setup-test'
$app = Join-Path $root 'app'
$uninstaller = Join-Path $app 'Uninstall BareSplorer.exe'

if (-not (Test-Path -LiteralPath $Setup -PathType Leaf)) { throw "Setup exe not found: $Setup" }
$Setup = (Resolve-Path -LiteralPath $Setup).Path
if (Test-Path $uninstKey) {
    throw "BareSplorer is already installed for this account ($uninstKey). Refusing to run, since the test would remove it."
}

$checks = 0
$failed = 0
function Check([string]$what, [bool]$ok) {
    $script:checks++
    if ($ok) { "OK   $what" } else { $script:failed++; "FAIL $what" }
}

# A leftover from an earlier run is ours to remove; a real install is refused above.
if (Test-Path -LiteralPath $root) { Remove-Item -LiteralPath $root -Recurse -Force }

"Installing $Setup silently into $app"
# NSIS wants /D last and unquoted, so the arguments go as one string.
$p = Start-Process -FilePath $Setup -ArgumentList "/S /D=$app" -PassThru -Wait
Check 'setup exits 0' ($p.ExitCode -eq 0)
Check 'BareSplorer.exe is installed' (Test-Path -LiteralPath (Join-Path $app 'BareSplorer.exe'))
Check 'LICENSE.txt is installed' (Test-Path -LiteralPath (Join-Path $app 'LICENSE.txt'))
Check 'notices are installed (licenses\Bare.txt)' (Test-Path -LiteralPath (Join-Path $app 'licenses\Bare.txt'))
Check 'uninstaller is installed' (Test-Path -LiteralPath $uninstaller)
# BareSplorer Player is on by default (when the build had libmpv): next to the app, not in a folder of its own
if (Test-Path -LiteralPath (Join-Path $app 'BareSplorerPlayer.exe')) {
    Check 'libmpv-2.dll is next to BareSplorerPlayer.exe' (Test-Path -LiteralPath (Join-Path $app 'libmpv-2.dll'))
    Check "mpv's license is installed" (Test-Path -LiteralPath (Join-Path $app 'licenses\mpv\LICENSE.GPL'))
} else { "     (no BareSplorer Player in this installer)" }
Check 'no staging folder is left (player)' (-not (Test-Path -LiteralPath (Join-Path $app 'player')))
Check 'HKCU Uninstall key exists' (Test-Path $uninstKey)
Check 'Start menu shortcut exists' (Test-Path -LiteralPath $shortcut)

if (Test-Path $uninstKey) {
    $entry = Get-ItemProperty $uninstKey
    Check 'DisplayName is BareSplorer' ($entry.DisplayName -eq 'BareSplorer')
    Check 'DisplayVersion is set' ([bool]$entry.DisplayVersion)
    Check 'InstallLocation is the test folder' ($entry.InstallLocation -eq $app)
    Check 'QuietUninstallString ends with /S' ($entry.QuietUninstallString -like '*/S')
}

if (Test-Path -LiteralPath $uninstaller) {
    "Uninstalling $uninstaller silently"
    $p = Start-Process -FilePath $uninstaller -ArgumentList '/S' -PassThru -Wait
    Check 'uninstaller exits 0' ($p.ExitCode -eq 0)
    # NSIS's uninstaller copies itself to %TEMP% and returns, so wait for that copy to finish.
    $until = (Get-Date).AddSeconds(30)
    while (((Test-Path -LiteralPath $app) -or (Test-Path $uninstKey)) -and (Get-Date) -lt $until) {
        Start-Sleep -Milliseconds 200
    }
    Check 'app files are gone' (-not (Test-Path -LiteralPath (Join-Path $app 'BareSplorer.exe')))
    Check 'uninstaller is gone' (-not (Test-Path -LiteralPath $uninstaller))
    Check 'install folder is gone' (-not (Test-Path -LiteralPath $app))
    Check 'HKCU Uninstall key is gone' (-not (Test-Path $uninstKey))
    Check 'HKCU app key is gone' (-not (Test-Path $appKey))
    Check 'Start menu shortcut is gone' (-not (Test-Path -LiteralPath $shortcut))
}

"$checks checks, $failed failed"
if ($failed) { exit 1 }
