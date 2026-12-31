# test_installer.ps1: smoke-tests a Conqueror setup exe, then removes it again.
#
#   powershell -ExecutionPolicy Bypass -File tools\test_installer.ps1 -Setup <newer setup.exe> [-Older <older setup.exe>] [-Media]
#
# Installs silently into a unique temp folder, checks the app files (including rg.exe and the licenses of ffmpeg, but
# no ffmpeg and no libmpv), the
# HKCU Uninstall key and the Start menu shortcut, then checks that an update and uninstall preserve a
# user-created file. With -Older, it also installs the older setup into its own test folder, puts a user file
# there, installs the newer setup over it, and checks DisplayVersion, the user file, and that files only the
# older install shipped are gone (the newer setup runs the older uninstaller first). Refuses to run while
# HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror exists, so a real install is never
# touched. -Media (with -Older) then downloads ffmpeg and libmpv from GitHub, as setup does at its end. Exits 0 when every hard check passes.
param(
    [Parameter(Mandatory = $true)][string]$Setup,
    [string]$Older = '',
    [switch]$Media
)

$ErrorActionPreference = 'Stop'

$uninstKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror'
$appKey = 'HKCU:\Software\Conqueror'
$shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'Conqueror.lnk'
$desktopShortcut = Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'Conqueror.lnk'
# The long path of the temp folder. On a runner, TEMP has a short name (RUNNER~1), and Get-ChildItem gives long ones.
$probe = Join-Path $env:TEMP "Conqueror-probe-$([guid]::NewGuid())"
[IO.File]::WriteAllText($probe, '')
$temp = (Get-ChildItem -LiteralPath $probe -File).DirectoryName
if ($temp -match '~\d') { $temp = (Get-ChildItem -LiteralPath $env:TEMP -File | Where-Object { $probe.EndsWith($_.Name) }).DirectoryName }
Remove-Item -LiteralPath $probe
$root = Join-Path $temp "Conqueror-setup-test-$([guid]::NewGuid())"
$app = Join-Path $root 'app'
$uninstaller = Join-Path $app 'Uninstall Conqueror.exe'

if (-not (Test-Path -LiteralPath $Setup -PathType Leaf)) { throw "Setup exe not found: $Setup" }
$Setup = (Resolve-Path -LiteralPath $Setup).Path
if ($Older) {
    if (-not (Test-Path -LiteralPath $Older -PathType Leaf)) { throw "Older setup exe not found: $Older" }
    $Older = (Resolve-Path -LiteralPath $Older).Path
}
if ((Test-Path $uninstKey) -or (Test-Path $appKey) -or
    (Test-Path -LiteralPath $shortcut) -or (Test-Path -LiteralPath $desktopShortcut)) {
    throw 'Conqueror installation entries already exist for this account. Use a clean account for this test.'
}

$checks = 0
$failed = 0
$newerVersion = $null
$newerInventory = @()
function Check([string]$what, [bool]$ok) {
    $script:checks++
    if ($ok) { "OK   $what" } else { $script:failed++; "FAIL $what" }
}
# Setup starts the helper of Conqueror, which goes on. Start-Process -Wait waits for it too, so this waits for the one program only.
function Start-AndWait([string]$file, [string]$arguments) {
    $p = Start-Process -FilePath $file -ArgumentList $arguments -PassThru
    $null = $p.Handle          # without it, Windows PowerShell gives no exit code
    if (-not $p.WaitForExit(300000)) { throw "$file did not end in 5 minutes" }
    $p
}
function Wait-Gone([string]$uninstallerPath) {
    # NSIS's uninstaller copies itself to %TEMP% and returns, so wait for that copy to finish.
    $until = (Get-Date).AddSeconds(30)
    while (((Test-Path -LiteralPath $uninstallerPath) -or (Test-Path $uninstKey)) -and (Get-Date) -lt $until) {
        Start-Sleep -Milliseconds 200
    }
}

"Installing $Setup silently into $app"
# NSIS wants /D last and unquoted, so the arguments go as one string.
$p = Start-AndWait $Setup "/S /NOMEDIA /D=$app"
Check 'setup exits 0' ($p.ExitCode -eq 0)
Check 'Conqueror.exe is installed' (Test-Path -LiteralPath (Join-Path $app 'Conqueror.exe'))
Check 'ConquerorVLC.exe is installed' (Test-Path -LiteralPath (Join-Path $app 'ConquerorVLC.exe'))
Check 'LICENSE.txt is installed' (Test-Path -LiteralPath (Join-Path $app 'LICENSE.txt'))
Check 'notices are installed (licenses\Bare.txt)' (Test-Path -LiteralPath (Join-Path $app 'licenses\Bare.txt'))
Check 'rg.exe is installed' (Test-Path -LiteralPath (Join-Path $app 'rg.exe'))
Check 'ripgrep licenses are installed (licenses\ripgrep)' (Test-Path -LiteralPath (Join-Path $app 'licenses\ripgrep') -PathType Container)
Check 'ripgrep COPYING is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ripgrep\COPYING'))
Check 'ripgrep LICENSE-MIT is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ripgrep\LICENSE-MIT'))
Check 'ripgrep UNLICENSE is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ripgrep\UNLICENSE'))
# setup has no media tools: Conqueror downloads them (tools/test_media.py). /NOMEDIA stops that, so this test needs no server
foreach ($name in 'ffmpeg.exe', 'ffprobe.exe', 'libmpv-2.dll', 'ffmpeg', 'mpv') {
    Check "setup installs no $name" (-not (Test-Path -LiteralPath (Join-Path $app $name)))
}
Check 'ffmpeg licenses are installed (licenses\ffmpeg)' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg') -PathType Container)
Check 'ffmpeg LICENSE.txt is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg\LICENSE.txt'))
Check 'ffmpeg COPYING.GPLv3 is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg\COPYING.GPLv3'))
Check 'ffmpeg SOURCE.txt is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg\SOURCE.txt'))
Check 'ffmpeg NOTICES.md is installed' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg\NOTICES.md'))
Check 'ffmpeg notice of libaom is installed (licenses\ffmpeg\notices\libaom.txt)' (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg\notices\libaom.txt'))
Check 'uninstaller is installed' (Test-Path -LiteralPath $uninstaller)
# Conqueror Player is on by default (when the build had libmpv): next to the app, not in a folder of its own
if (Test-Path -LiteralPath (Join-Path $app 'ConquerorPlayer.exe')) {
    Check "mpv's license is installed" (Test-Path -LiteralPath (Join-Path $app 'licenses\mpv\LICENSE.GPL'))
} else { "     (no Conqueror Player in this installer)" }
Check 'no staging folder is left (player)' (-not (Test-Path -LiteralPath (Join-Path $app 'player')))
# the goz service option is off by default, and a silent setup never asks for an administrator
Check 'no goz folder (its option is off by default)' (-not (Test-Path -LiteralPath (Join-Path $app 'goz')))
Check 'HKCU Uninstall key exists' (Test-Path $uninstKey)
Check 'Start menu shortcut exists' (Test-Path -LiteralPath $shortcut)

if (Test-Path $uninstKey) {
    $entry = Get-ItemProperty $uninstKey
    $newerVersion = $entry.DisplayVersion
    Check 'DisplayName is Conqueror' ($entry.DisplayName -eq 'Conqueror')
    Check 'DisplayVersion is set' ([bool]$entry.DisplayVersion)
    Check 'InstallLocation is the test folder' ($entry.InstallLocation -eq $app)
    Check 'QuietUninstallString ends with /S' ($entry.QuietUninstallString -like '*/S')
}
if (Test-Path -LiteralPath $app) {
    $newerInventory = @(Get-ChildItem -LiteralPath $app -Recurse -File -Force |
        ForEach-Object { $_.FullName.Substring($app.Length + 1) })
}

if (Test-Path -LiteralPath $uninstaller) {
    $mpvNotices = Join-Path $app 'licenses\mpv'
    $userFile = Join-Path $mpvNotices 'user-notes.txt'
    $contents = 'Keep this file across updates and uninstall.'
    [void][IO.Directory]::CreateDirectory($mpvNotices)
    [IO.File]::WriteAllText($userFile, $contents)

    # A program has the dialog DLL loaded, as each app that opened a file dialog. Setup must still replace the file.
    $dll = Get-ChildItem -LiteralPath $app -Filter 'ConquerorDialog-*.dll' | Select-Object -First 1
    Check 'the dialog DLL is installed' ([bool]$dll)
    $ready = Join-Path $root 'loaded.txt'
    $hold = "`$k = Add-Type -PassThru -Name K -MemberDefinition '[DllImport(`"kernel32`", CharSet = CharSet.Unicode)] public static extern IntPtr LoadLibraryExW(string f, IntPtr h, uint flags);'; " +
        "[IO.File]::WriteAllText('$ready', `$k::LoadLibraryExW('$($dll.FullName)', [IntPtr]::Zero, 1)); Start-Sleep 600"
    $code = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($hold))
    $holder = Start-Process powershell -ArgumentList "-NoProfile -EncodedCommand $code" -PassThru -WindowStyle Hidden
    try {
        $until = (Get-Date).AddSeconds(60)
        while (-not ((Test-Path -LiteralPath $ready) -and (Get-Content -LiteralPath $ready)) -and (Get-Date) -lt $until) { Start-Sleep -Milliseconds 200 }
        Check 'a program has the dialog DLL loaded' ((Test-Path -LiteralPath $ready) -and (Get-Content -LiteralPath $ready) -ne '0')

        'Updating the test installation silently'
        $p = Start-AndWait $Setup "/S /NOMEDIA /D=$app"
        Check 'update exits 0' ($p.ExitCode -eq 0)
        Check 'update moves the loaded dialog DLL' (Test-Path -LiteralPath ($dll.FullName -replace '\.dll$', '.old1.dll'))
        Check 'update writes the dialog DLL again' (Test-Path -LiteralPath $dll.FullName)
        Check 'update writes the files after it (rg.exe)' (Test-Path -LiteralPath (Join-Path $app 'rg.exe'))
    } finally {
        Stop-Process -Id $holder.Id -Force -ErrorAction SilentlyContinue
        $holder.WaitForExit()
        Remove-Item -LiteralPath $ready -ErrorAction SilentlyContinue   # the end of the test removes only an empty folder
    }
    Check 'update preserves user file' ((Test-Path -LiteralPath $userFile) -and [IO.File]::ReadAllText($userFile) -eq $contents)

    "Uninstalling $uninstaller silently"
    $p = Start-AndWait $uninstaller '/S'
    Check 'uninstaller exits 0' ($p.ExitCode -eq 0)
    Wait-Gone $uninstaller
    Check 'app files are gone' (-not (Test-Path -LiteralPath (Join-Path $app 'Conqueror.exe')))
    Check 'no dialog DLL is left' (-not (Get-ChildItem -LiteralPath $app -Filter 'ConquerorDialog*' -ErrorAction SilentlyContinue))
    Check 'uninstaller is gone' (-not (Test-Path -LiteralPath $uninstaller))
    Check 'VLC helper is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'ConquerorVLC.exe')))
    Check 'mpv license is gone' (-not (Test-Path -LiteralPath (Join-Path $mpvNotices 'LICENSE.GPL')))
    Check 'rg.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'rg.exe')))
    Check 'ripgrep licenses are gone' (-not (Test-Path -LiteralPath (Join-Path $app 'licenses\ripgrep')))
    Check 'ffmpeg.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'ffmpeg\ffmpeg.exe')))
    Check 'ffprobe.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'ffmpeg\ffprobe.exe')))
    Check 'the folder ffmpeg is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'ffmpeg')))
    Check 'the folder mpv is gone' (-not (Test-Path -LiteralPath (Join-Path $app 'mpv')))
    Check 'ffmpeg licenses are gone' (-not (Test-Path -LiteralPath (Join-Path $app 'licenses\ffmpeg')))
    Check 'user file is preserved' ((Test-Path -LiteralPath $userFile) -and [IO.File]::ReadAllText($userFile) -eq $contents)
    Check 'HKCU Uninstall key is gone' (-not (Test-Path $uninstKey))
    Check 'HKCU app key is gone' (-not (Test-Path $appKey))
    Check 'Start menu shortcut is gone' (-not (Test-Path -LiteralPath $shortcut))
    if (!$failed) {
        Remove-Item -LiteralPath $userFile
        foreach ($folder in @($mpvNotices, (Join-Path $app 'licenses'), $app, $root)) {
            if (Test-Path -LiteralPath $folder) { [IO.Directory]::Delete($folder) }
        }
    }
}

if ($Older) {
    if ((Test-Path $uninstKey) -or (Test-Path $appKey) -or
        (Test-Path -LiteralPath $shortcut) -or (Test-Path -LiteralPath $desktopShortcut)) {
        throw 'Conqueror installation entries still exist before the older-setup upgrade test.'
    }
    $rootOlder = Join-Path $temp "Conqueror-upgrade-test-$([guid]::NewGuid())"
    $appOlder = Join-Path $rootOlder 'app'
    $uninstallerOlder = Join-Path $appOlder 'Uninstall Conqueror.exe'

    "Installing older setup $Older silently into $appOlder"
    $p = Start-AndWait $Older "/S /NOMEDIA /D=$appOlder"
    Check 'older setup exits 0' ($p.ExitCode -eq 0)
    $olderInventory = @()
    if (Test-Path -LiteralPath $appOlder) {
        $olderInventory = @(Get-ChildItem -LiteralPath $appOlder -Recurse -File -Force |
            ForEach-Object { $_.FullName.Substring($appOlder.Length + 1) })
    }
    $mpvNoticesOlder = Join-Path $appOlder 'licenses\mpv'
    $userFileOlder = Join-Path $mpvNoticesOlder 'upgrade-notes.txt'
    $contentsOlder = 'Keep this file across an upgrade from the older setup.'
    [void][IO.Directory]::CreateDirectory($mpvNoticesOlder)
    [IO.File]::WriteAllText($userFileOlder, $contentsOlder)

    "Updating the older installation with $Setup silently"
    $p = Start-AndWait $Setup "/S /NOMEDIA /D=$appOlder"
    Check 'newer setup over the older install exits 0' ($p.ExitCode -eq 0)
    if (Test-Path $uninstKey) {
        $entry = Get-ItemProperty $uninstKey
        Check 'DisplayVersion after the upgrade is the newer version' ($entry.DisplayVersion -eq $newerVersion)
        Check 'InstallLocation after the upgrade is the test folder' ($entry.InstallLocation -eq $appOlder)
    } else {
        Check 'HKCU Uninstall key exists after the upgrade' $false
    }
    Check 'upgrade preserves the user file' ((Test-Path -LiteralPath $userFileOlder) -and
        [IO.File]::ReadAllText($userFileOlder) -eq $contentsOlder)

    # the media tools of the older version stay in use until the download is complete
    foreach ($pair in @('ffmpeg.exe', 'ffmpeg'), @('ffprobe.exe', 'ffmpeg'), @('libmpv-2.dll', 'mpv')) {
        if ($olderInventory -contains $pair[0]) {
            Check "$($pair[0]) of the older version is in the folder $($pair[1])" (Test-Path -LiteralPath (Join-Path $appOlder "$($pair[1])\$($pair[0])"))
        }
    }

    # a wrong list would skip checks without a word
    Check 'the lists of files are right' ($olderInventory -contains 'Conqueror.exe' -and $newerInventory -contains 'Conqueror.exe')
    $stale = @($olderInventory | Where-Object { $newerInventory -notcontains $_ })
    $leftover = @($stale | Where-Object { Test-Path -LiteralPath (Join-Path $appOlder $_) })
    if ($leftover.Count -gt 0) {
        Check ("files only the older install shipped are gone ($($leftover.Count) of $($stale.Count) left, " +
            "for example $($leftover[0]))") $false
    } else {
        Check "files only the older install shipped are gone ($($stale.Count) checked)" $true
    }

    if ($Media) {
        'Downloading the media packages'
        $p = Start-AndWait (Join-Path $appOlder 'Conqueror.exe') '--get-media'
        Check 'the download exits 0' ($p.ExitCode -eq 0)
        foreach ($file in 'ffmpeg\ffmpeg.exe', 'ffmpeg\ffprobe.exe', 'ffmpeg\package.txt', 'mpv\libmpv-2.dll', 'mpv\package.txt') {
            Check "$file is there after the download" (Test-Path -LiteralPath (Join-Path $appOlder $file))
        }
        $told = "$(& (Join-Path $appOlder 'ffmpeg\ffmpeg.exe') -version | Select-Object -First 1)"
        Check "ffmpeg runs ($told)" ($told -like 'ffmpeg version*')
        $left = @(Get-ChildItem -LiteralPath $appOlder -Directory | Where-Object { $_.Name -match '\.(new|old)$' })
        Check 'the download leaves no folder .new or .old' ($left.Count -eq 0)
    }

    if (Test-Path -LiteralPath $uninstallerOlder) {
        "Uninstalling the upgraded test installation silently"
        $p = Start-AndWait $uninstallerOlder '/S'
        Check 'uninstall after the upgrade exits 0' ($p.ExitCode -eq 0)
        Wait-Gone $uninstallerOlder
        Check 'after the upgrade, rg.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'rg.exe')))
        Check 'after the upgrade, ripgrep licenses are gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'licenses\ripgrep')))
        Check 'after the upgrade, ffmpeg.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'ffmpeg\ffmpeg.exe')))
        Check 'after the upgrade, ffprobe.exe is gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'ffmpeg\ffprobe.exe')))
        Check 'after the upgrade, the folders ffmpeg and mpv are gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'ffmpeg')) -and
            -not (Test-Path -LiteralPath (Join-Path $appOlder 'mpv')))
        Check 'after the upgrade, ffmpeg licenses are gone' (-not (Test-Path -LiteralPath (Join-Path $appOlder 'licenses\ffmpeg')))
        Check 'after the upgrade, Uninstall key is gone' (-not (Test-Path $uninstKey))
        Check 'after the upgrade, user file is preserved' ((Test-Path -LiteralPath $userFileOlder) -and
            [IO.File]::ReadAllText($userFileOlder) -eq $contentsOlder)
    } else {
        Check 'uninstaller exists after the upgrade' $false
    }
    if (!$failed) { Remove-Item -LiteralPath $rootOlder -Recurse -Force -ErrorAction SilentlyContinue }
}

"$checks checks, $failed failed"
if ($failed) { exit 1 }
