# sign_plugin.ps1: makes a signing key, and signs a Conqueror plugin (docs/plans/m14-workspaces.md, section 3.2).
#
#   powershell -ExecutionPolicy Bypass -File tools\sign_plugin.ps1 -NewKey -Key <key.json> -Publisher "Ana"
#   powershell -ExecutionPolicy Bypass -File tools\sign_plugin.ps1 -Key <key.json> -Plugin <plugin folder>
#
# -NewKey makes an ECDSA P-256 key and writes it to <key.json>. The file has the private key: keep it secret, and do
# not put it in a plugin folder. The sign step writes <plugin folder>\plugin.sig. The signature is over the 64 hex
# digits of the digest of the plugin: the SHA-256 of one line "<name lower case>\t<size>\t<SHA-256 hex>\n" for
# plugin.json and each .lua file, in the order of the lower-case names. Sign again after each change to a file.
param(
    [Parameter(Mandatory = $true)][string]$Key,
    [string]$Plugin,
    [string]$Publisher,
    [switch]$NewKey
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Core

function ConvertTo-Hex([byte[]]$b) { -join ($b | ForEach-Object { $_.ToString('x2') }) }
function Get-Sha256([byte[]]$b) { ConvertTo-Hex ([System.Security.Cryptography.SHA256]::Create().ComputeHash($b)) }
function ConvertTo-LowerAscii([string]$s) { [regex]::Replace($s, '[A-Z]', { param($m) $m.Value.ToLowerInvariant() }) }

$curve = [System.Security.Cryptography.ECCurve+NamedCurves]::nistP256

if ($NewKey) {
    if (-not $Publisher) { throw 'Give -Publisher with -NewKey.' }
    if (Test-Path $Key) { throw "$Key is there already. Give a new file name." }
    $ec = [System.Security.Cryptography.ECDsa]::Create($curve)
    $p = $ec.ExportParameters($true)
    $json = [ordered]@{
        publisher = $Publisher
        d = [Convert]::ToBase64String($p.D)
        x = [Convert]::ToBase64String($p.Q.X)
        y = [Convert]::ToBase64String($p.Q.Y)
    } | ConvertTo-Json
    [System.IO.File]::WriteAllText($Key, $json, (New-Object System.Text.UTF8Encoding $false))
    "Wrote the key of $Publisher to $Key. Keep this file secret."
    if (-not $Plugin) { return }
}

if (-not $Plugin) { throw 'Give -Plugin <plugin folder>.' }
$k = Get-Content $Key -Raw | ConvertFrom-Json
$params = New-Object System.Security.Cryptography.ECParameters
$params.Curve = $curve
$params.D = [Convert]::FromBase64String($k.d)
$q = New-Object System.Security.Cryptography.ECPoint
$q.X = [Convert]::FromBase64String($k.x)
$q.Y = [Convert]::FromBase64String($k.y)
$params.Q = $q
$ec = [System.Security.Cryptography.ECDsa]::Create($params)

# The files of the digest: plugin.json and the .lua files (as plugins.c reads them), not plugin.sig.
$files = Get-ChildItem -LiteralPath $Plugin -File | Where-Object { $_.Name -ieq 'plugin.json' -or $_.Name -match '\.lua$' }
if (-not ($files | Where-Object { $_.Name -ieq 'plugin.json' })) { throw "$Plugin has no plugin.json." }
$rows = foreach ($f in $files) {
    $bytes = [System.IO.File]::ReadAllBytes($f.FullName)
    [pscustomobject]@{ Name = (ConvertTo-LowerAscii $f.Name); Line = "{0}`t{1}`t{2}`n" -f (ConvertTo-LowerAscii $f.Name), $bytes.Length, (Get-Sha256 $bytes) }
}
$names = [string[]]($rows | ForEach-Object { $_.Name })
[Array]::Sort($names, [StringComparer]::Ordinal)
$list = -join ($names | ForEach-Object { $n = $_; ($rows | Where-Object { $_.Name -ceq $n }).Line })
$digest = Get-Sha256 ([System.Text.Encoding]::UTF8.GetBytes($list))

$sig = $ec.SignData([System.Text.Encoding]::ASCII.GetBytes($digest), [System.Security.Cryptography.HashAlgorithmName]::SHA256)
$pub = New-Object byte[] 64
[Array]::Copy($params.Q.X, 0, $pub, 0, 32)
[Array]::Copy($params.Q.Y, 0, $pub, 32, 32)
$out = [ordered]@{
    publisher = $k.publisher
    key = [Convert]::ToBase64String($pub)
    signature = [Convert]::ToBase64String($sig)
} | ConvertTo-Json
[System.IO.File]::WriteAllText((Join-Path $Plugin 'plugin.sig'), $out, (New-Object System.Text.UTF8Encoding $false))
"Signed $Plugin as $($k.publisher). Digest $digest."
