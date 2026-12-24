# The version data of ConquerorRemote.exe (remote/build.rs) agrees with the data of a C program (src/version.rc.in).
# It reads the two files only. It does not start them.
param([Parameter(Mandatory)][string]$Program, [Parameter(Mandatory)][string]$Reference)
$ErrorActionPreference = 'Stop'
$a = (Get-Item -LiteralPath $Program).VersionInfo
$b = (Get-Item -LiteralPath $Reference).VersionInfo
$bad = 0
foreach ($name in 'CompanyName', 'ProductName', 'ProductVersion', 'FileVersion', 'LegalCopyright', 'Language',
                  'FileVersionRaw', 'ProductVersionRaw') {
    if (-not "$($a.$name)" -or "$($a.$name)" -ne "$($b.$name)") {
        Write-Host "${name}: '$($a.$name)', expected '$($b.$name)'"
        $bad++
    }
}
foreach ($pair in @(@('InternalName', 'ConquerorRemote'), @('OriginalFilename', 'ConquerorRemote.exe'),
                    @('FileDescription', 'Conqueror network and remote locations'))) {
    if ("$($a.($pair[0]))" -cne $pair[1]) {
        Write-Host "$($pair[0]): '$($a.($pair[0]))', expected '$($pair[1])'"
        $bad++
    }
}
exit $bad
