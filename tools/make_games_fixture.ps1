# Makes a disposable folder with made-up games for the Games view (docs/plans/m23-games.md).
# The layout is the one that games_places_folder reads: Steam, Epic, GOG, Galaxy, Xbox (also Xbox\Games, for games without a launcher) and User.
# Use it with CONQUEROR_GAMES_ROOT=<Root> in a build with CONQUEROR_DEV_TOOLS.
# The script does not read the launchers of this PC and it starts no program.
param(
    [string]$Root = "$env:TEMP\conqueror-games-fixture",
    [switch]$Empty
)
$ErrorActionPreference = 'Stop'

$temp = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\') + '\'
$Root = [IO.Path]::GetFullPath($Root).TrimEnd('\')
if (-not $Root.StartsWith($temp, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Root must be a folder below $temp"
}
$marker = Join-Path $Root '.conqueror-games-fixture'
if (Test-Path -LiteralPath $Root) {
    if (-not (Test-Path -LiteralPath $marker)) { throw "$Root has no fixture marker. The script does not remove it." }
    Remove-Item -LiteralPath $Root -Recurse -Force
}

$utf8 = New-Object Text.UTF8Encoding $false
function New-Folder([string]$rel) {
    $p = Join-Path $Root $rel
    [void][IO.Directory]::CreateDirectory($p)
    return $p
}
function Write-Text([string]$rel, [string]$text) {
    $p = Join-Path $Root $rel
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($p))
    [IO.File]::WriteAllText($p, $text, $utf8)
}
# A file of zero bytes with a given size.
function Write-Blank([string]$rel, [int]$bytes) {
    $p = Join-Path $Root $rel
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($p))
    $f = [IO.File]::Create($p)
    $f.SetLength($bytes)
    $f.Close()
}
function ConvertTo-Escaped([string]$s) { return $s.Replace('\', '\\') }

[void][IO.Directory]::CreateDirectory($Root)
Write-Text '.conqueror-games-fixture' "Made by tools/make_games_fixture.ps1.`r`n"
if ($Empty) {
    Write-Output "$Root : 0 games"
    return
}

Add-Type -AssemblyName System.Drawing

function New-Cover([string]$rel, [string]$name, [int]$index) {
    $p = Join-Path $Root $rel
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($p))
    $colours = @(
        @('1F4E79', '0B1A2E'), @('8C3B1E', '2B0F08'), @('1E6F5C', '07231D'), @('6B2D7A', '1B0A22'),
        @('A87B12', '33240A'), @('2E5E2A', '0D1F0C'), @('9B2242', '2C0812'), @('33518F', '0E1530'),
        @('5A5A6E', '15151C'), @('0F7C8C', '05262B'), @('B4531F', '2F1406'), @('41307A', '100B26'))
    $pair = $colours[$index % $colours.Count]
    $top = [Drawing.ColorTranslator]::FromHtml('#' + $pair[0])
    $bottom = [Drawing.ColorTranslator]::FromHtml('#' + $pair[1])
    $bmp = New-Object Drawing.Bitmap 600, 900
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.TextRenderingHint = [Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    $area = New-Object Drawing.Rectangle 0, 0, 600, 900
    $back = New-Object Drawing.Drawing2D.LinearGradientBrush $area, $top, $bottom, ([single](60 + 15 * ($index % 5)))
    $g.FillRectangle($back, $area)
    $shape = New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(70, 255, 255, 255))
    switch ($index % 3) {
        0 { $g.FillEllipse($shape, 130, 140, 340, 340) }
        1 {
            $points = [Drawing.Point[]]@(
                (New-Object Drawing.Point 300, 110), (New-Object Drawing.Point 500, 470), (New-Object Drawing.Point 100, 470))
            $g.FillPolygon($shape, $points)
        }
        2 {
            $g.TranslateTransform(300, 300)
            $g.RotateTransform(45)
            $g.FillRectangle($shape, -130, -130, 260, 260)
            $g.ResetTransform()
        }
    }
    $font = New-Object Drawing.Font 'Segoe UI', 58, ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
    $format = New-Object Drawing.StringFormat
    $format.Alignment = [Drawing.StringAlignment]::Center
    $format.LineAlignment = [Drawing.StringAlignment]::Center
    $box = New-Object Drawing.RectangleF 30, 520, 540, 340
    $g.DrawString($name, $font, [Drawing.Brushes]::White, $box, $format)
    $bmp.Save($p, [Drawing.Imaging.ImageFormat]::Jpeg)
    $format.Dispose(); $font.Dispose(); $shape.Dispose(); $back.Dispose(); $g.Dispose(); $bmp.Dispose()
}

$now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
function Get-Ago([double]$days) { return [long]($now - $days * 86400 - 60) }

# ---- Steam: two libraries. -1 days: no time of the last play. ----
$second = 'SteamLibrary 2'
$chateau = 'Ch' + [char]0x00E2 + 'teau ' + [char]0x00C9 + 'clipse'
$long = 'The Extraordinary Voyage of the Clockwork Lighthouse Keeper and the Seven Forgotten Islands: Complete Collector''s Edition'
$steam = @(
    # id, library, name, folder, GB, days ago, cover, mods, saved
    @(100100, 'Steam', 'Lantern Harbor', 'Lantern Harbor', 42.6, 0, $true, 'Mods', $true),
    @(100200, 'Steam', 'Iron Orchard', 'Iron Orchard', 8.4, 1, $true, 'BepInEx\plugins', $true),
    @(100300, $second, 'Tidefall 2', 'Tidefall 2', 148.0, 3, $true, 'workshop', $true),
    @(100400, $second, 'Paper Kingdoms: Deluxe', 'Paper Kingdoms Deluxe', 2.1, 6, $true, '', $true),
    @(100500, 'Steam', $long, 'Clockwork Lighthouse', 17.3, 12, $true, '', $false),
    @(100600, 'Steam', $chateau, 'Chateau Eclipse', 63.9, 27, $true, '', $true),
    @(100700, $second, 'Moss and Marble', 'Moss and Marble', 0.18, 90, $true, '', $false),
    @(100800, $second, 'Orbit Bakery', 'Orbit Bakery', 1.3, 400, $true, '', $false),
    @(100900, 'Steam', 'Frostline Courier', 'Frostline Courier', 24.8, -1, $true, 'Mods', $false),
    @(101000, $second, 'Quiet Comet', 'Quiet Comet', 5.7, -1, $true, '', $false),
    @(101100, $second, 'Dune Signal', 'Dune Signal', 91.5, -1, $false, '', $false),
    @(101200, 'Steam', 'Pocket Glacier', 'Pocket Glacier', 0.64, -1, $false, '', $false)
)

[void](New-Folder 'Steam\steamapps\common')
[void](New-Folder "$second\steamapps\common")
$lib0 = ConvertTo-Escaped (Join-Path $Root 'Steam')
$lib1 = ConvertTo-Escaped (Join-Path $Root $second)
Write-Text 'Steam\steamapps\libraryfolders.vdf' @"
"libraryfolders"
{
    "0" { "path" "$lib0" }
    "1" { "path" "$lib1" }
}
"@

$index = 0
$times = ''
foreach ($s in $steam) {
    $id, $lib, $name, $folder, $gb, $days, $cover, $mods, $saved = $s
    $size = [long]($gb * 1e9)
    $played = 0
    if ($days -ge 0) { $played = Get-Ago $days }
    $dir = "$lib\steamapps\common\$folder"
    [void](New-Folder $dir)
    Write-Text "$lib\steamapps\appmanifest_$id.acf" @"
"AppState"
{
    "appid" "$id"
    "name" "$name"
    "installdir" "$folder"
    "StateFlags" "4"
    "SizeOnDisk" "$size"
    "LastPlayed" "$played"
}
"@
    if ($days -ge 0) { $times += " `"$id`" { `"LastPlayed`" `"$played`" `"Playtime`" `"$(37 * ($days + 1) * ($index + 1))`" }`r`n" }
    if ($cover) { New-Cover "Steam\appcache\librarycache\$id\library_600x900.jpg" $name $index }
    if ($mods -eq 'workshop') { Write-Text "$lib\steamapps\workshop\content\$id\1\readme.txt" 'A made-up mod.' }
    elseif ($mods) { Write-Text "$dir\$mods\readme.txt" 'A made-up mod.' }
    if ($saved) { Write-Text ("User\Saved Games\" + $name.Replace(':', '') + '\slot1.sav') 'save' }
    $index++
}
Write-Text 'Steam\userdata\1\config\localconfig.vdf' "`"UserLocalConfigStore`" { `"Software`" { `"Valve`" { `"Steam`" { `"apps`" {`r`n$times} } } } }"
Write-Text 'Steam\steamapps\appmanifest_999999.acf' "`"AppState`"`r`n{`r`n    `"appid`" `"999999`"`r`n    `"name`" `"Damaged"

# ---- Epic Games: two games here, two on a drive letter that no drive has. ----
$used = [Environment]::GetLogicalDrives() | ForEach-Object { $_.Substring(0, 1).ToUpperInvariant() }
$letter = $null
foreach ($code in 90..68) {
    if ($used -notcontains [string][char]$code) { $letter = [string][char]$code; break }
}
if (-not $letter) { throw 'No free drive letter.' }

$epic = @(
    # id, name, folder, GB, away, mods
    @('Ember', 'Ember Atlas', 'Ember Atlas', 36.2, $false, $true),
    @('Velvet', 'Velvet Circuit', 'Velvet Circuit', 3.9, $false, $false),
    @('Meadow', 'Far Meadow', 'Far Meadow', 71.0, $true, $false),
    @('Summit', 'Summit Relay', 'Summit Relay', 12.5, $true, $false)
)
[void](New-Folder 'Epic')
foreach ($e in $epic) {
    $id, $name, $folder, $gb, $away, $mods = $e
    if ($away) {
        $dir = "${letter}:\Games\$folder"
    } else {
        $dir = New-Folder "EpicGames\$folder"
        if ($mods) { Write-Text "EpicGames\$folder\Mods\readme.txt" 'A made-up mod.' }
    }
    $json = ConvertTo-Escaped $dir
    $size = [long]($gb * 1e9)
    Write-Text "Epic\$id.item" @"
{"AppName":"$id","DisplayName":"$name","InstallLocation":"$json","InstallSize":$size,
 "CatalogNamespace":"fixture","CatalogItemId":"item$id","MainGameAppName":"$id","AppCategories":["games"]}
"@
}
Write-Text 'Epic\Damaged.item' '{"AppName":"Damaged","DisplayName":'

# ---- GOG: the size comes from the folder. ----
$stone = 'GOG\Stone Path'
Write-Text "$stone\goggame-1207000001.info" ('{"gameId":"1207000001","rootGameId":"1207000001","name":"Stone Path",' +
    '"playTasks":[{"isPrimary":true,"path":"stonepath.exe"}]}')
Write-Blank "$stone\stonepath.exe" 1MB
Write-Blank "$stone\data\world.pak" 12MB
Write-Blank "$stone\data\sound.pak" 4MB
Write-Text "$stone\Mods\readme.txt" 'A made-up mod.'
Write-Text 'User\Saved Games\Stone Path\slot1.sav' 'save'
Write-Text 'GOG\Broken Well\goggame-1207000002.info' '{"gameId":"1207000002","name":'
[void](New-Folder 'Galaxy')

# ---- Xbox: the size comes from the folder. ----
$gamingRoot = [byte[]](0x52, 0x47, 0x42, 0x58, 1, 0, 0, 0) + [Text.Encoding]::Unicode.GetBytes("XboxGames`0")
[void](New-Folder 'Xbox')
[IO.File]::WriteAllBytes((Join-Path $Root 'Xbox\.GamingRoot'), $gamingRoot)
$reef = 'Xbox\XboxGames\Glass Reef'
Write-Text "$reef\Content\MicrosoftGame.config" @'
<?xml version="1.0" encoding="utf-8"?>
<Game configVersion="1">
  <Identity Name="Fixture.GlassReef" Publisher="CN=Fixture" Version="1.0.0.0"/>
  <ExecutableList><Executable Name="reef.exe" Id="Game"/></ExecutableList>
  <ShellVisuals DefaultDisplayName="Glass Reef" Square480x480Logo="logo.jpg"/>
</Game>
'@
New-Cover "$reef\Content\logo.jpg" 'Glass Reef' 9
Write-Blank "$reef\Content\reef.exe" 2MB
Write-Blank "$reef\Content\reef.pak" 18MB
Write-Text "$reef\Mods\readme.txt" 'A made-up mod.'
Write-Text 'User\Saved Games\Glass Reef\slot1.sav' 'save'
Write-Text 'Xbox\XboxGames\Torn Page\Content\MicrosoftGame.config' '<?xml version="1.0"?><Game><Identity Name="Fixture.Torn"'

foreach ($d in 'User\Documents', 'User\AppData\Roaming', 'User\AppData\Local', 'User\AppData\LocalLow') { [void](New-Folder $d) }

$count = $steam.Count + $epic.Count + 5
# ---- Games without a launcher, in the usual folder of a drive. ----
function Copy-Program([string]$rel) {   # a small program of Windows, for its icon. Nothing starts it.
    $p = Join-Path $Root $rel
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($p))
    Copy-Item -LiteralPath "$env:windir\System32\charmap.exe" -Destination $p
}
Copy-Program 'Xbox\Games\Pebble.Quest.v1.4-GRP\PebbleQuest.exe'
Write-Blank 'Xbox\Games\Pebble.Quest.v1.4-GRP\data.pak' 7000000
Write-Blank 'Xbox\Games\Pebble.Quest.v1.4-GRP\unins000.exe' 4000
Write-Text 'Xbox\Games\Moss Copy\goggame-4242.info' '{"gameId":"4242","rootGameId":"4242","name":"Moss and Lanterns","playTasks":[{"isPrimary":true,"path":"moss.exe"}]}'
Copy-Program 'Xbox\Games\Moss Copy\moss.exe'
Write-Blank 'Xbox\Games\Harbor Tales\Harbor\Binaries\Win64\Harbor-Win64-Shipping.exe' 3000000
New-Cover 'Xbox\Games\Harbor Tales\cover.jpg' 'Harbor Tales' 7

# A game that no search finds: add it by hand in a test.
Copy-Program 'Desk\odd\bin\x64\run_me.exe'

Write-Output "$Root : $count games (not connected: 2, on drive ${letter}:)"
