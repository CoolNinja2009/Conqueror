<#
rust_notices.ps1: writes the license notices of the Rust crates in a program (ConquerorRemote.exe) to one text file.

    tools\rust_notices.ps1 -Manifest remote\Cargo.toml -Out <file> [-Cargo <cargo.exe>] [-Program <name>] [-Features <names>]

The list comes from "cargo tree": the normal dependencies for the Windows target, so build tools and test crates
are not in it. For each crate, the file has its name, version and license, then the text of its license files
(LICENSE*, COPYING*, NOTICE*, UNLICENSE*) from the cargo registry. cmake/remote.cmake runs this script when
Cargo.lock changes, and the installer puts the file in licenses\.
#>
param([Parameter(Mandatory)][string]$Manifest, [Parameter(Mandatory)][string]$Out, [string]$Cargo = 'cargo',
    [string]$Program = 'ConquerorRemote.exe', [string]$Features = '')
# exit codes are checked below: 'Stop' would make Windows PowerShell treat cargo's progress on stderr as a failure

# a feature of the crate can add crates (the feature write of disk/ adds chacha20)
$more = @(); if ($Features) { $more = '--features', $Features }
$tree = & $Cargo tree --manifest-path $Manifest --locked @more -e normal --target x86_64-pc-windows-msvc --prefix none `
    --format '{p}' 2>$null
if ($LASTEXITCODE) { throw 'cargo tree failed' }
$wanted = @{}
foreach ($line in $tree) {
    # "name v1.2.3", with " (*)" for a repeat and " (C:\...)" for the local package
    if ($line -match '^(\S+) v(\S+)(\s|$)' -and $line -notmatch '\((?!\*\))[A-Za-z]:\\') { $wanted["$($Matches[1]) $($Matches[2])"] = $true }
}

$meta = (& $Cargo metadata --manifest-path $Manifest --locked @more --format-version 1 2>$null) -join "`n" | ConvertFrom-Json
if ($LASTEXITCODE) { throw 'cargo metadata failed' }

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("${Program}: the Rust crates in this program, and their licenses.")
[void]$sb.AppendLine('Each crate is used under one of the licenses that it offers.')
[void]$sb.AppendLine()
$count = 0
foreach ($p in ($meta.packages | Sort-Object name, version)) {
    if (-not $wanted.ContainsKey("$($p.name) $($p.version)") -or -not $p.source) { continue }
    $count++
    $dir = Split-Path -Parent $p.manifest_path
    [void]$sb.AppendLine(('=' * 78))
    [void]$sb.AppendLine("$($p.name) $($p.version): $($p.license)")
    if ($p.repository) { [void]$sb.AppendLine($p.repository) }
    [void]$sb.AppendLine(('=' * 78))
    $sources = @(Get-ChildItem -LiteralPath $dir -Directory | Get-ChildItem -File)      # a library of another project inside the crate (zstd)
    $files = @(Get-ChildItem -LiteralPath $dir -File) + $sources | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE|UNLICENSE)' } |
        Sort-Object Name
    if (-not $files) { [void]$sb.AppendLine("(The crate has no license file. Its license is $($p.license).)") }
    foreach ($f in $files) {
        [void]$sb.AppendLine("--- $($f.FullName.Substring($dir.Length + 1))")
        [void]$sb.AppendLine((Get-Content -LiteralPath $f.FullName -Raw).TrimEnd())
        [void]$sb.AppendLine()
    }
    [void]$sb.AppendLine()
}
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Out) | Out-Null
[System.IO.File]::WriteAllText($Out, $sb.ToString(), (New-Object System.Text.UTF8Encoding $false))
"Rust notices: $count crates in $Out"
