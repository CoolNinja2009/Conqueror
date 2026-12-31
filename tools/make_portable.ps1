<#
make_portable.ps1: makes the portable ZIP from the files of the setup program.

    tools\make_portable.ps1 [-Build <build folder>]

Writes <build folder>\Conqueror-<version>-portable.zip. tools\make_installer.ps1 runs this script at its end. The ZIP gets the
files that CPack staged for the setup program, so both have the same programs with the same signatures.

The ZIP has one folder, Conqueror. The file Conqueror.portable in it turns portable mode on (src/portable.h). The ZIP has no
folder ConquerorData, so a new version that the user extracts over an old one keeps the settings. It has no goz, because
goz is a Windows service.
#>
param([string]$Build = '')
$ErrorActionPreference = 'Stop'
if (-not $Build) { $Build = Join-Path (Split-Path -Parent $PSScriptRoot) 'build-msvc' }
$Build = (Resolve-Path -LiteralPath $Build).Path

# CPack names its staging folder as the setup program. The name in CPackConfig.cmake is the name of this build.
$config = Get-Content -LiteralPath (Join-Path $Build 'CPackConfig.cmake') -Raw
if ($config -notmatch 'set\(CPACK_PACKAGE_FILE_NAME "(Conqueror-[^"]+)-setup"\)') { throw 'CPackConfig.cmake has no name of a setup program' }
$name = $Matches[1]
$stage = Join-Path $Build "_CPack_Packages\win64\NSIS\$name-setup"
if (-not (Test-Path -LiteralPath (Join-Path $stage 'Conqueror.exe'))) { throw "No files of the setup program in $stage. Run tools\make_installer.ps1." }

$work = Join-Path $Build 'portable'
$app = Join-Path $work 'Conqueror'
if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
$null = New-Item -ItemType Directory -Path $app
Get-ChildItem -LiteralPath $stage -Force | Where-Object { $_.Name -notin 'goz', 'player' } | Copy-Item -Destination $app -Recurse
# Setup puts the player next to Conqueror.exe too (cmake/NSIS.template.in)
$player = Join-Path $stage 'player'
if (Test-Path -LiteralPath $player) {
    Get-ChildItem -LiteralPath $player -File | Copy-Item -Destination $app
    $folder = Join-Path $player 'visualizer'     # a build can be without pictures
    if (Test-Path -LiteralPath $folder) { Copy-Item -LiteralPath $folder -Destination $app -Recurse }
    Get-ChildItem -LiteralPath (Join-Path $player 'licenses') | Copy-Item -Destination (Join-Path $app 'licenses') -Recurse
}
# Setup has no ffmpeg and no libmpv, because Conqueror downloads them. A portable copy downloads nothing, so the ZIP has them (cmake/packaging.cmake).
foreach ($line in Get-Content -LiteralPath (Join-Path $Build 'media-files.txt') -Encoding UTF8 | Where-Object { $_ }) {
    $name, $file = $line -split '\|', 2
    $folder = Join-Path $app $name
    $null = New-Item -ItemType Directory -Path $folder -Force
    Copy-Item -LiteralPath $file -Destination $folder
}
# The text of portable_set in src/portable.c
[IO.File]::WriteAllText((Join-Path $app 'Conqueror.portable'), "Conqueror keeps its state in the folder ConquerorData next to this file.`r`n")

$zip = Join-Path $Build "$name-portable.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Push-Location $work
try {
    # Compress-Archive of Windows PowerShell is slow, and its older versions write paths that other programs cannot read
    & cmake -E tar cf $zip --format=zip -- Conqueror
    if ($LASTEXITCODE) { throw 'cmake could not make the ZIP' }
} finally { Pop-Location }
Remove-Item -LiteralPath $work -Recurse -Force
"Portable: $zip ($([math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 1)) MB)"
