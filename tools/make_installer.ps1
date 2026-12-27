<#
make_installer.ps1: builds Conqueror (MSVC, Release), its setup wizard and the portable ZIP.

    tools\make_installer.ps1 [-Rg <path to rg.exe>] [-Build <build folder>] [-DiskWrites] [-Prerelease beta]

Writes <build folder>\Conqueror-<version>-setup.exe and Conqueror-<version>-portable.zip (tools\make_portable.ps1). Needs Visual Studio 2022 and NSIS 3
(https://nsis.sourceforge.io). The installer ships ripgrep: CMake fetches its pinned release, or -Rg names
another rg.exe, whose license files must be next to it, as they are in ripgrep's release zip.

The build has no developer tools (CONQUEROR_DEV_TOOLS=OFF). The build folder keeps this value: to develop in the
same folder, configure it again with -DCONQUEROR_DEV_TOOLS=ON.

Without -DiskWrites, the Disks view only looks at disks, and the setup program has no program that writes to a disk
(src/disks_release.h). Use -DiskWrites only after the disk tests of docs/notes/release-test-0.2.0.md pass.

-Prerelease gives a test release its label: the setup program is then Conqueror-<version>-beta-setup.exe.
#>
param([string]$Rg = '', [string]$Build = '', [switch]$DiskWrites, [string]$Prerelease = '')
# exit codes are checked below: 'Stop' would make Windows PowerShell treat cmake's warnings on stderr as failures
$root = Split-Path -Parent $PSScriptRoot
if (-not $Build) { $Build = Join-Path $root 'build-msvc' }

$nsis = @("${env:ProgramFiles(x86)}\NSIS", "$env:ProgramFiles\NSIS") | Where-Object { Test-Path "$_\makensis.exe" } |
    Select-Object -First 1
if (-not $nsis -and -not (Get-Command makensis -ErrorAction SilentlyContinue)) {
    throw 'NSIS 3 is needed to make the installer: https://nsis.sourceforge.io'
}
if ($nsis) { $env:PATH = "$nsis;$env:PATH" }

$configure = @('-S', $root, '-B', $Build, '-G', 'Visual Studio 17 2022', '-A', 'x64', "-DSPLORER_RG_EXE=$Rg",
    '-DCONQUEROR_DEV_TOOLS=OFF', "-DCONQUEROR_DISK_WRITES=$(if ($DiskWrites) { 'ON' } else { 'OFF' })", "-DCONQUEROR_PRERELEASE=$Prerelease")
# once SDL3 and ripgrep have been fetched, don't go online for them again
if ((Test-Path (Join-Path $Build '_deps\sdl3-src')) -and ($Rg -or (Test-Path (Join-Path $Build '_deps\ripgrep-src')))) {
    $configure += '-DFETCHCONTENT_FULLY_DISCONNECTED=ON'
}
& cmake @configure
if ($LASTEXITCODE) { throw 'cmake configure failed' }
# installer_files (cmake/packaging.cmake): Conqueror and the programs that its own target does not build
& cmake --build $Build --config Release --target installer_files
if ($LASTEXITCODE) { throw 'build failed' }
Push-Location $Build
try {
    # the cpack beside this cmake: another one (MSYS, Chocolatey) may come first on PATH
    $cpack = Join-Path (Split-Path (Get-Command cmake).Source) 'cpack.exe'
    & $cpack -C Release
    if ($LASTEXITCODE) { throw 'cpack failed' }
} finally { Pop-Location }
Get-ChildItem $Build -Filter 'Conqueror-*-setup.exe' | Sort-Object LastWriteTime | Select-Object -Last 1 |
    ForEach-Object { "Installer: $($_.FullName) ($([math]::Round($_.Length / 1MB, 1)) MB)" }
& (Join-Path $PSScriptRoot 'make_portable.ps1') -Build $Build
