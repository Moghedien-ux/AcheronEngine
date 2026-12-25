# Fetches the free models of the sample scene "Cove" (Content/Scenes/Cove.achscene).
#   powershell -NoProfile -ExecutionPolicy Bypass -File Tools\samples\fetch_cove.ps1
# Source: Poly Haven (https://polyhaven.com), licence CC0: free for any use, no credit required.
# They land in Content\External\PolyHaven, which git ignores. Files that are there with the right checksum are not loaded again.
param([string]$To = (Join-Path $PSScriptRoot '..\..\Content\External\PolyHaven'), [string]$Only = '', [Collections.IDictionary]$List, [string[]]$Ground = @('coast_sand_01', 'aerial_grass_rock'), [string]$GroundSize = '4k', [string[]]$GroundMaps = @('Diffuse', 'nor_gl', 'arm'))
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$agent = 'asset-browser/1.0'
if (-not $List) { $List = [ordered]@{
  '4k' = 'dutch_ship_large_01 modular_wooden_pier modular_fort_01 coastal_cliff_01 coastal_cliff_02 coastal_cliff_04 coast_rocks_01 coast_rocks_02 coast_rocks_03 coast_land_rocks_02 coast_land_rocks_03 coast_land_rocks_04 sand_rocks_small_01 namaqualand_boulder_02 namaqualand_boulder_03 namaqualand_boulder_04 island_tree_01 island_tree_02 island_tree_03 searsia_burchellii searsia_lucida shrub_02 grass_medium_01 grass_bermuda_01 treasure_chest wooden_barrels_01 dead_tree_trunk_02'
  '2k' = 'cannon_01 wine_barrel_01 wooden_crate_01 wooden_crate_02 wooden_lantern_01 vintage_oil_lamp wooden_bucket_01 stone_fire_pit dry_branches_medium_01 dead_tree_trunk wooden_ladder brass_goblets Barrel_01'
} }
$want = @()
foreach ($res in $list.Keys) { foreach ($id in $list[$res] -split ' ') {
  if ($Only -and $id -notmatch $Only) { continue }
  $all = Invoke-RestMethod "https://api.polyhaven.com/files/$id" -UserAgent $agent
  $f = $all.gltf.$res.gltf
  $want += [pscustomobject]@{ Url = $f.url; Md5 = $f.md5; File = Join-Path $To "$id\$id.gltf" }
  foreach ($p in $f.include.PSObject.Properties) { $want += [pscustomobject]@{ Url = $p.Value.url; Md5 = $p.Value.md5; File = Join-Path $To ("$id\" + ($p.Name -replace '/', '\')) } }
  # The leaves' opacity is a map of its own; the importer finds it beside the colour map.
  foreach ($p in $all.PSObject.Properties) { if ($p.Name -match 'alpha$' -and $p.Name -notmatch 'glass|flame') {
    $a = $p.Value.$res.png
    $want += [pscustomobject]@{ Url = $a.url; Md5 = $a.md5; File = Join-Path $To "$id\textures\$(Split-Path $a.url -Leaf)" }
  } }
} }
foreach ($id in $Ground) {  # the ground, for Content\Cove\Beach.gltf
  if ($Only -and $id -notmatch $Only) { continue }
  $all = Invoke-RestMethod "https://api.polyhaven.com/files/$id" -UserAgent $agent
  foreach ($map in $GroundMaps) {
    $a = $all.$map.$GroundSize.jpg; $name = if ($a) { Split-Path $a.url -Leaf }
    if (-not $a -and $map -eq 'Diffuse') { $a = $all.col_01.$GroundSize.jpg; $name = "${id}_diff_$GroundSize.jpg" }  # cloth comes in several colours: the first
    if ($a) { $want += [pscustomobject]@{ Url = $a.url; Md5 = $a.md5; File = Join-Path $To "$id\$name" } }
    elseif ($map -ne 'Displacement') { throw "$id has no $map" }
  }
}
foreach ($w in $want) { if ($w.Url -notlike 'https://dl.polyhaven.org/*' -or $w.File -match '\.\.\\\.\.\\[^C]') { throw "unexpected address: $($w.Url)" } }
function Get-Missing($of) { $of | Where-Object { -not (Test-Path $_.File) -or (Get-FileHash $_.File -Algorithm MD5).Hash -ne $_.Md5 } }
$missing = @(Get-Missing $want)
"$($want.Count) files, $($missing.Count) to load"
for ($round = 0; $missing.Count -and $round -lt 4; ++$round) {
  $config = Join-Path $env:TEMP 'acheron_fetch.txt'
  $missing | ForEach-Object { "url = `"$($_.Url)`""; "output = `"$($_.File -replace '\\', '/')`"" } | Set-Content $config -Encoding ASCII
  & curl.exe -sS -Z --retry-all-errors --parallel-max 8 --create-dirs --retry 4 --fail -A $agent -K $config
  Remove-Item $config
  $missing = @(Get-Missing $missing)
}
if ($missing.Count) { $missing | ForEach-Object { "MISSING $($_.File)" }; exit 1 }
'FETCH_OK'
