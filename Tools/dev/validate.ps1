# ==========================================================================
#  Validation matrix. Run after Tools\dev\build.bat printed BUILD_OK.
#    powershell -ExecutionPolicy Bypass -File Tools\dev\validate.ps1 [-Quick]
#  Every row must show rc=0 and valErr=0, self-tests must say PASSED.
#  Exit code = number of failed rows. Logs: Tools\logs\validate\*.log
# ==========================================================================
#  The GPU-validation rows spend minutes on one CPU thread each (the debug layer patches every shader), so
#  $Parallel of them run side by side; everything else runs alone.
#  -Rows a,b runs only these of the editor rows ("none" = none of them); the packaged game, the demo and the image compares always run.
#  -Share (from run_validate): gives the GPU lock back while the GPU-validation rows and the packaged game run (lib\common.ps1).
param([switch]$Quick, [int]$Parallel = 4, [string]$Rows = '', [switch]$Share)
if ($Share) { . "$PSScriptRoot\lib\common.ps1" }
$root  = Resolve-Path "$PSScriptRoot\..\.."
$build = Join-Path $root "build-acheron"
$logs  = Join-Path $root "Tools\logs\validate"
New-Item -ItemType Directory -Force $logs | Out-Null
Set-Location $build

$runs = @(
  @("selftest_default", "--frames 240 --debug --selftest --select", "Gold Sphere"),
  @("selftest_phase3",  "--frames 120 --debug --selftest --phase3-demo"),
  @("gbv_phase3",       "--frames 60 --gpu-validation --phase3-demo")
)
# The rows run side by side: the longest (8 minutes) goes first, or everything waits for it at the end.
if (-not $Quick) { $runs += , @("gbv_dof", "--frames 40 --gpu-validation --phase3-demo --dof 8.4,1.8,85 --dof-cinematic") }
if (-not $Quick) {
  $runs += @(
    @("gbv_quad",        "--frames 60 --gpu-validation --viewports 4 --phase3-demo --shading-contrast 10"),
    @("gbv_forward",     "--frames 60 --gpu-validation --forward"),
    @("gbv_csm_binning", "--frames 60 --gpu-validation --csm --binning --objects 10000"),
    @("gbv_csm_movers",  "--frames 60 --gpu-validation --csm --objects 10000 --phase3-demo --play 40"),
    @("gbv_noasync",     "--frames 60 --gpu-validation --no-async --phase3-demo"),
    @("gbv_breaking",    "--frames 90 --gpu-validation --breaking-demo 60 --deterministic --play 80"),
    @("dbg_noclouds",    "--frames 60 --debug --no-clouds --phase3-demo"),
    @("dbg_noatmo",      "--frames 60 --debug --no-atmo --no-fog --phase3-demo"),
    @("dbg_view14",      "--frames 60 --debug --view 14 --phase3-demo"),
    @("dbg_full_shading", "--frames 60 --debug --no-lean-shading --creature-demo"),
    @("dbg_streaming",   "--frames 400 --debug --flythrough --texture-budget 8"),
    @("dbg_cluster_stream", "--frames 400 --debug --statue-gallery 48 --flythrough --cluster-pool 8 --cluster-lod-px 0.5"),
    @("gbv_cluster_stream", "--frames 40 --gpu-validation --statue-gallery 48 --cluster-pool 8 --sw-raster-min-tris 0"),
    @("gbv_cluster_lod", "--frames 60 --gpu-validation --cluster-field 100 --cluster-copies 9 --sw-raster-min-tris 0"),
    @("gbv_impostors",   "--frames 60 --gpu-validation --forest 5000 --time 10 --day-speed 24 --camera-strafe 0.3"),
    @("dbg_megatexture", "--frames 400 --debug --megatexture --flythrough --texture-budget 12"),
    @("gbv_megatexture", "--frames 60 --gpu-validation --megatexture --flythrough --texture-budget 12"),
    @("dbg_terrain",     "--frames 400 --debug --large-terrain 4 --flythrough --exact-coverage"),
    @("gbv_terrain",     "--frames 60 --gpu-validation --large-terrain 2 --flythrough"),
    @("gbv_terrain_fwd", "--frames 60 --gpu-validation --large-terrain 2 --forward --csm"),
    @("dbg_screens",     "--frames 300 --debug --scene ../Content/Scenes/Screens.achscene --play 290"),  # T26.9: cameras, films, things in a menu
    @("dbg_cave",        "--frames 700 --debug --deterministic --viewport-size 960,540 --scene ../Content/Scenes/Cave.achscene --play 690"),  # T26.10: holes in the land
    @("gbv_cave",        "--frames 40 --gpu-validation --deterministic --viewport-size 960,540 --scene ../Content/Scenes/Cave.achscene --play 30"),
    @("gbv_screens",     "--frames 40 --gpu-validation --deterministic --viewport-size 960,540 --scene ../Content/Scenes/Screens.achscene --play 30"),
    @("gbv_ocean",       "--frames 40 --gpu-validation --ocean"),
    @("gbv_underwater",  "--frames 40 --gpu-validation --ocean --camera 20,-1.6,0,0.6,0.08"),
    @("gbv_river",       "--frames 40 --gpu-validation --large-terrain 2 --river"),
    @("dbg_ocean_fwd",   "--frames 60 --debug --ocean --forward"),
    @("dbg_biome",       "--frames 300 --debug --large-terrain 4 --biome --flythrough --terrain-speed 60"),
    @("gbv_biome",       "--frames 60 --gpu-validation --large-terrain 2 --biome"),
    @("dbg_grass",       "--frames 300 --debug --large-terrain 4 --grass --camera 0,62,0,0,0 --camera-strafe 0.05"),
    @("gbv_grass",       "--frames 40 --gpu-validation --large-terrain 2 --grass --camera-on-ground --camera 2,1.7,5,0.2,0.1"),
    @("dbg_trails",      "--frames 300 --debug --large-terrain 2 --trails --snow 1 --camera-on-ground --camera 0,2.6,5,0,-0.4"),
    @("gbv_trails",      "--frames 60 --gpu-validation --large-terrain 2 --trails --snow 1 --camera-on-ground --camera 0,2.6,5,0,-0.4"),
    @("gbv_creature",    "--frames 60 --gpu-validation --creature-demo"),
    @("gbv_cloth",       "--frames 60 --gpu-validation --cloth-demo --creature-run"),
    @("dbg_cloth",       "--frames 400 --debug --cloth-demo --creature-run"),
    @("gbv_face",        "--frames 60 --gpu-validation --face-demo"),
    @("gbv_crowd",       "--frames 40 --gpu-validation --crowd 12"),
    @("gbv_coat",        "--frames 40 --gpu-validation --creature-demo --fur-strands 0"),
    @("gbv_coarse",      "--frames 40 --gpu-validation --large-terrain 2 --shading-contrast 10"),
    @("dbg_crowd",       "--frames 300 --debug --crowd 50 --camera-strafe 0.02"),
    @("dbg_vram_textures", "--frames 500 --debug --streaming-gallery --no-texture-feedback --vram-budget 1100"),
    @("dbg_vram_drop",   "--frames 500 --debug --large-terrain 2 --biome --grass --camera-on-ground --camera 2,1.7,5,0.2,0.05 --vram-budget 800 --vram-budget-frames 150,350"),
    @("dbg_no_mt",       "--frames 120 --debug --crowd 10 --no-mt-frame"),
    @("dbg_preset_low",  "--frames 300 --debug --large-terrain 2 --biome --grass --camera-on-ground --camera 2,1.7,5,0.2,0.05 --preset low"),
    @("gbv_preset_cine", "--frames 30 --gpu-validation --phase3-demo --preset cinematic"),
    @("gbv_smoke",       "--frames 60 --gpu-validation --smoke-demo"),
    @("gbv_rain",        "--frames 40 --gpu-validation --phase3-demo --weather storm"),
    @("gbv_combat",      "--frames 60 --gpu-validation --combat-demo --interface Content/Interface/GameMenu.achui"),
    @("gbv_hero",        "--frames 40 --gpu-validation --hero-demo"),
    @("dbg_cove",        "--frames 60 --debug --scene ../Content/Scenes/Cove.achscene --camera -11,3.6,-30,2.6,0.05"),  # T16.7: cut-out leaves (Tools/samples/fetch_cove.ps1)
    @("gbv_cove",        "--frames 24 --gpu-validation --viewport-size 960,540 --scene ../Content/Scenes/Cove.achscene --camera -11,3.6,-30,2.6,0.05"),
    @("dbg_valley",      "--frames 420 --debug --scene ../Content/Scenes/Valley.achscene --camera -22,53.6,-165,0.55,0 --play 400"),  # T16.8: the large test world (Tools/samples/fetch_valley.ps1, make_valley.js)
    @("dbg_valley_fwd",  "--frames 40 --debug --viewport-size 960,540 --scene ../Content/Scenes/Valley.achscene --camera -22,53.6,-165,0.55,0 --play 30 --forward --csm"),
    @("gbv_valley",      "--frames 24 --gpu-validation --viewport-size 960,540 --scene ../Content/Scenes/Valley.achscene --camera 70,57.6,-43,1.5,0.02"),
    @("gbv_people",      "--frames 60 --gpu-validation --viewport-size 960,540 --deterministic --scene ../Content/Scenes/Crowd.achscene --play 55 --camera 0,3.2,-46,0,-0.14"),  # T26.12: shared vertices
    @("dbg_hero",        "--frames 900 --debug --hero-demo"),
    @("dbg_night",       "--frames 200 --debug --forest 5000 --time 20.6 --day-speed 0.3"),  # T20.2: sun to moon
    @("dbg_gameplay",    "--frames 240 --debug --scene ../Content/Scenes/Gameplay.achscene --play 235"),  # T21.5
    @("dbg_walkers",     "--frames 700 --debug --deterministic --scene ../Content/Scenes/MotionMatching.achscene --play 690 --ui", "wait 60; hold w 120; hold d 60; hold s 200"),  # T26.11: motion matching
    @("dbg_people",      "--frames 300 --debug --deterministic --scene ../Content/Scenes/Crowd.achscene --play 290 --camera 0,3.2,-46,0,-0.14"),  # T26.12
    @("dbg_dynbones",    "--frames 300 --debug --deterministic --dynamic-bones-demo --play 280"),
    @("dbg_duel",        "--frames 700 --debug --deterministic --scene ../Content/Scenes/Duel.achscene --play 690 --ui", "wait 10; press Q 3; wait 48; press J 3; wait 40; press PadX 3; wait 50; press K 3; wait 90; stick 0.7 0.7; press PadB 3; wait 60; stick 0 0; press J 3; wait 40; press J 3"),  # T21.6
    @("dbg_pack",        "--frames 700 --debug --deterministic --scene ../Content/Scenes/Pack.achscene --show-ai --play 690 --ui", "wait 60; hold W 230"),  # T24.2
    @("dbg_story",       "--frames 420 --debug --deterministic --scene ../Content/Scenes/Well.achscene --story Content/Stories/Examples/WellOpens.achcut --ui", "wait 20; click time:7.5; wait 5; click Key Camera; wait 5; click In the Game; wait 200"),  # T24.3
    @("dbg_graph",       "--frames 200 --debug --deterministic --scene ../Content/Scenes/Gameplay.achscene --open-graph Content/Classes/Examples/GraphDoor.achgraph --ui", "wait 10; click Larger; wait 5; click Add Node; wait 3; type log; wait 2; key Enter; wait 3; key ctrl+Z; wait 3; key ctrl+P; wait 60"),  # T21.4
    @("gbv_magic",       "--frames 90 --gpu-validation --magic-demo --deterministic"),
    @("dbg_magic_fwd",   "--frames 90 --debug --magic-demo --deterministic --forward --csm"),
    @("dbg_pacing",      "--frames 400 --debug --phase3-demo --vsync --low-latency --fps-limit 60"),
    @("dbg_smoke_oit",   "--frames 120 --debug --smoke-demo --particle-oit --preset low"),
    @("dbg_creature_fwd", "--frames 60 --debug --creature-demo --forward --csm")
  )
}
if (-not (Test-Path (Join-Path $PSScriptRoot "..\..\Content\External\PolyHaven\island_tree_02"))) {
  $runs = @($runs | Where-Object { $_[1] -notmatch "Cove\.achscene" })
  "dbg_cove, gbv_cove   skipped: Tools\samples\fetch_cove.ps1 has not been run here"
}
if (-not (Test-Path (Join-Path $PSScriptRoot "..\..\Content\Valley\Ram.gltf")) -or -not (Test-Path (Join-Path $PSScriptRoot "..\..\Content\External\PolyHaven\fir_tree_01"))) {
  $runs = @($runs | Where-Object { $_[1] -notmatch "Valley\.achscene" })
  "dbg_valley, dbg_valley_fwd, gbv_valley   skipped: Tools\samples\fetch_valley.ps1 has not been run here"
}
if ($Rows) { $wanted = $Rows -split ','; $runs = @($runs | Where-Object { $wanted -contains $_[0] }) }
$script:fail = 0
function Get-RowArgs($r) { return @($r[1] -split ' ') + @($r | Select-Object -Skip 2) }   # extra items = args with spaces
function Test-Row($r, [string]$out, $rc) {
  $v  = [regex]::Match($out, "validation errors this run: (\d+)").Groups[1].Value
  $st = [regex]::Match($out, "Self test [^\r\n]*").Value
  $bad = ($rc -ne 0) -or ($v -ne "0") -or ($r[1] -match "--selftest" -and $st -notmatch "PASSED")
  if ($r[1] -match "--cluster-field|--statue-gallery") {
    # T10.3: the GPU cut must equal the CPU reference (selectClusterCut) exactly.
    $m = [regex]::Match(($out -replace "\s+", " "), "camera cut GPU (\d+) clusters / (\d+) triangles, CPU reference (\d+) clusters / (\d+) triangles")
    $bad = $bad -or -not $m.Success -or $m.Groups[1].Value -ne $m.Groups[3].Value -or $m.Groups[2].Value -ne $m.Groups[4].Value
    $st = if ($m.Success) { "cut GPU $($m.Groups[1].Value) / CPU $($m.Groups[3].Value) clusters" } else { "no cluster LOD check" }
    if ($r[1] -match "--statue-gallery") {
      # T10.5: no resident page without its parents, and the pool was really too small.
      $s = [regex]::Match(($out -replace "\s+", " "), "Cluster streaming on: .*?(\d+) loaded / (\d+) evicted.*?(\d+) dependency violations")
      $bad = $bad -or -not $s.Success -or $s.Groups[3].Value -ne "0" -or ($r[1] -match "--flythrough" -and [int]$s.Groups[2].Value -eq 0)
      $st += ", pages in $($s.Groups[1].Value) out $($s.Groups[2].Value)"
    }
  }
  if ($r[1] -match "--ocean|--dof") {
    # T12.1 / T14.4: the passes really ran.
    $on = if ($r[1] -match "--ocean") { $out -match "GPU Ocean" } else { $out -match "Depth of field: on" }
    $bad = $bad -or -not $on
    $st = if ($on) { "passes ran" } else { "passes missing" }
  }
  if ($r[1] -match "--megatexture") {
    # T10.7: tiles stream, are evicted, and the peak never passes the budget.
    $m = [regex]::Match(($out -replace "\s+", " "), "Texture tiles: .*?(\d+) loaded / (\d+) evicted, peak ([\d.]+) MiB")
    $budget = [double][regex]::Match($r[1], "--texture-budget (\d+)").Groups[1].Value
    $bad = $bad -or -not $m.Success -or [int]$m.Groups[1].Value -eq 0 -or [double]$m.Groups[3].Value -gt $budget -or ($r[1] -match "--frames 400" -and [int]$m.Groups[2].Value -eq 0)
    $st = if ($m.Success) { "tiles in $($m.Groups[1].Value) out $($m.Groups[2].Value), peak $($m.Groups[3].Value) of $budget MiB" } else { "no texture tiles" }
  }
  if ($r[1] -match "--large-terrain") {
    # T11.1: tiles stream in, patches are drawn, and no pixel shows a crack.
    $m = [regex]::Match(($out -replace "\s+", " "), "Large terrain: \d+ levels, (\d+) tiles resident .*?(\d+) uploaded, (\d+) evicted.*?\| (\d+) patches")
    $h = [regex]::Match(($out -replace "\s+", " "), "Large terrain holes: (\d+) pixels")
    $bad = $bad -or -not $m.Success -or [int]$m.Groups[1].Value -eq 0 -or ($r[1] -notmatch "--forward" -and [int]$m.Groups[4].Value -eq 0) -or ($r[1] -match "--exact-coverage" -and (-not $h.Success -or $h.Groups[1].Value -ne "0"))
    $st = if ($m.Success) { "terrain $($m.Groups[1].Value) tiles, $($m.Groups[4].Value) patches$(if ($h.Success) { ", $($h.Groups[1].Value) hole pixels" })" } else { "no terrain" }
    # T11.2: pixels ask for pages of the ground's virtual texture, and they are baked with the scene's roads.
    $vt = [regex]::Match(($out -replace "\s+", " "), "Terrain virtual texture: \d+ levels, (\d+) of \d+ pages resident, (\d+) asked for.*?\| (\d+) baked.*?\| (\d+) roads")
    $bad = $bad -or -not $vt.Success -or [int]$vt.Groups[2].Value -eq 0 -or [int]$vt.Groups[3].Value -lt [int]$vt.Groups[1].Value -or [int]$vt.Groups[4].Value -eq 0
    $st += if ($vt.Success) { ", $($vt.Groups[1].Value) texture pages" } else { ", no virtual texture" }
  }
  if ($r[1] -match "--grass") {
    # T11.4: blades were drawn and something could bend them.
    $g = [regex]::Match(($out -replace "\s+", " "), "Grass: (\d+) blocks, (\d+) mesh shader groups \(up to ([\d.]+) M blades\), (\d+) pushers")
    $bad = $bad -or -not $g.Success -or $g.Groups[2].Value -eq "0" -or $g.Groups[4].Value -eq "0"
    $st += if ($g.Success) { ", up to $($g.Groups[3].Value) M blades" } else { ", no grass" }
  }
  if ($r[1] -match "--trails") {
    # T11.6: two soles and two balls pressed into the snow.
    $d = [regex]::Match(($out -replace "\s+", " "), "Ground deformation: (\d+) stamps")
    $bad = $bad -or -not $d.Success -or [int]$d.Groups[1].Value -lt 4
    $st += if ($d.Success) { ", $($d.Groups[1].Value) stamps" } else { ", no ground deformation" }
  }
  if ($r[1] -match "--biome") {
    # T11.3: tiles are placed, every instance fits, and some are meshes.
    $b = [regex]::Match(($out -replace "\s+", " "), "Biomes: \d+ species, (\d+) tiles .*?, (\d+) instances, (\d+) drawn as meshes \| \d+ tiles placed, (\d+) instances did not fit")
    $bad = $bad -or -not $b.Success -or [int]$b.Groups[2].Value -eq 0 -or [int]$b.Groups[3].Value -eq 0 -or $b.Groups[4].Value -ne "0"
    $st += if ($b.Success) { ", $($b.Groups[2].Value) plants on $($b.Groups[1].Value) tiles" } else { ", no biome" }
  }
  if ($r[1] -match "--forest") {
    # T10.6: every atlas baked or loaded, impostors drawn and casting shadows (in any frame: pages are cached, the last frame often redraws none).
    $m = [regex]::Match(($out -replace "\s+", " "), "Impostors on: (\d+) objects, (\d+) drawn, (\d+) \(object, shadow page\) pairs.*?(\d+) waiting \| drew into shadow pages in (\d+) frames")
    $bad = $bad -or -not $m.Success -or [int]$m.Groups[2].Value -eq 0 -or [int]$m.Groups[5].Value -eq 0 -or $m.Groups[4].Value -ne "0"
    $st = if ($m.Success) { "impostors $($m.Groups[2].Value) drawn, shadows drawn in $($m.Groups[5].Value) frames" } else { "no impostors" }
  }
  if ($r[1] -match "--vram-budget (\d+)") {
    # T15.5: textures stay below the budget at full quality; a budget that falls costs quality and nothing is missing once it is back.
    $limit = [int]$Matches[1]; $flat = $out -replace "\s+", " "
    $p = [regex]::Match($flat, "Video memory: process (\d+) MiB"); $v5 = [regex]::Match($flat, "(\d+) MiB missing, quality step (\d+) of")
    $short = $flat -match "Video memory is short"; $drop = $r[1] -match "--vram-budget-frames"
    $bad = $bad -or -not $p.Success -or -not $v5.Success -or $v5.Groups[1].Value -ne "0" -or $(if ($drop) { -not $short } else { $short -or [int]$p.Groups[1].Value -gt $limit })
    $st += " memory $($p.Groups[1].Value) MiB, limit $limit, step $($v5.Groups[2].Value)"
  }
  if ($bad) { $script:fail++ }
  "{0,-18} rc={1} valErr={2} {3} {4}" -f $r[0], $rc, $v, $st, ($(if ($bad) { "<-- FAIL" } else { "" }))
}

foreach ($r in $runs | Where-Object { $_[1] -notmatch '--gpu-validation' }) {
  $argv = Get-RowArgs $r
  $out = & .\AcheronStudio.exe @argv 2>&1 | Out-String
  $rc = $LASTEXITCODE
  Set-Content -Path (Join-Path $logs "$($r[0]).log") -Value $out -Encoding utf8
  Test-Row $r $out $rc
}
$gbv = if ($Share) { Enter-GbvLock } else { $null }
try {
$waiting = New-Object System.Collections.Queue
foreach ($r in $runs | Where-Object { $_[1] -match '--gpu-validation' }) { $waiting.Enqueue($r) }
$running = @()
while ($waiting.Count -gt 0 -or $running.Count -gt 0) {
  while ($waiting.Count -gt 0 -and $running.Count -lt $Parallel) {
    # Both would generate the same world file when it is missing.
    if ($waiting.Peek()[1] -match '--large-terrain' -and @($running | Where-Object { $_[0][1] -match '--large-terrain' }).Count) { break }
    $r = $waiting.Dequeue()
    $log = Join-Path $logs "$($r[0]).log"
    $argv = (Get-RowArgs $r | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $p = Start-Process -FilePath (Join-Path $build 'AcheronStudio.exe') -ArgumentList $argv -WorkingDirectory $build -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle   # keeps ExitCode readable
    $running += , @($r, $p, $log)
  }
  Start-Sleep -Milliseconds 500
  $left = @()
  foreach ($x in $running) {
    if (-not $x[1].HasExited) { $left += , $x; continue }
    $x[1].WaitForExit()
    $out = [IO.File]::ReadAllText($x[2], [Text.Encoding]::UTF8) + [IO.File]::ReadAllText("$($x[2]).err", [Text.Encoding]::UTF8)
    [IO.File]::WriteAllText($x[2], $out, (New-Object Text.UTF8Encoding $true))  # the errors go to stderr: keep them in the row's log
    Remove-Item "$($x[2]).err" -ErrorAction SilentlyContinue
    Test-Row $x[0] $out $x[1].ExitCode
  }
  $running = $left
}

# Packaged game: cook the Phase 3 demo, run the standalone player under GPU validation.
$pkg = Join-Path $logs "pkg"
if (Test-Path $pkg) { Remove-Item -Recurse -Force $pkg }
& .\AcheronStudio.exe --frames 30 --phase3-demo --package $pkg 2>&1 | Out-Null
$player = Get-ChildItem $pkg -Filter "*.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
if ($player) {
  Push-Location $pkg
  $g = & $player.FullName --frames 120 --gpu-validation 2>&1 | Out-String
  $grc = $LASTEXITCODE; Pop-Location
  Set-Content -Path (Join-Path $logs "game.log") -Value $g -Encoding utf8
  $ge = [regex]::Match($g, "validation errors: (\d+)").Groups[1].Value
  $bad = ($grc -ne 0) -or ($ge -ne "0"); if ($bad) { $fail++ }
  "{0,-18} rc={1} valErr={2} {3}" -f "packaged_game", $grc, $ge, ($(if ($bad) { "<-- FAIL" } else { "" }))
  Push-Location $pkg  # T15.3: the settings menu over the game
  $g = & $player.FullName --frames 60 --debug --menu --preset low 2>&1 | Out-String
  $grc = $LASTEXITCODE; Pop-Location
  Set-Content -Path (Join-Path $logs "game_menu.log") -Value $g -Encoding utf8
  $ge = [regex]::Match($g, "validation errors: (\d+)").Groups[1].Value
  $bad = ($grc -ne 0) -or ($ge -ne "0"); if ($bad) { $fail++ }
  "{0,-18} rc={1} valErr={2} {3}" -f "packaged_menu", $grc, $ge, ($(if ($bad) { "<-- FAIL" } else { "" }))
  $saves = Join-Path $pkg "check"  # T21.7: one run saves and quits, the next one loads it
  foreach ($step in @(@("packaged_save", "--save-game", "1 saved"), @("packaged_load", "--load-save", "1 loaded"))) {
    Push-Location $pkg
    $g = & $player.FullName --frames 60 --debug --save-dir $saves $step[1] check 2>&1 | Out-String
    $grc = $LASTEXITCODE; Pop-Location
    Set-Content -Path (Join-Path $logs "$($step[0]).log") -Value $g -Encoding utf8
    $ge = [regex]::Match($g, "validation errors: (\d+)").Groups[1].Value
    $bad = ($grc -ne 0) -or ($ge -ne "0") -or ($g -notmatch $step[2]); if ($bad) { $fail++ }
    "{0,-18} rc={1} valErr={2} {3}" -f $step[0], $grc, $ge, ($(if ($bad) { "<-- FAIL" } else { "" }))
  }
} else { $fail++; "packaged_game      package step produced no exe <-- FAIL" }
} finally { Exit-GbvLock $gbv }
$gpuTok = if ($Share) { Enter-GpuLock 'validate' } else { $null }
try {

$d = & .\GpuDrivenDemo.exe --frames 60 --debug 2>&1 | Out-String
$drc = $LASTEXITCODE
$de = [regex]::Match($d, "validation errors this run: (\d+)").Groups[1].Value
$bad = ($drc -ne 0) -or ($de -ne "0"); if ($bad) { $fail++ }
"{0,-18} rc={1} valErr={2} {3}" -f "gpu_driven_demo", $drc, $de, ($(if ($bad) { "<-- FAIL" } else { "" }))

# T6.2 golden-image compares: warnings at first (rc=3 = image regression), not failures.
$golden = Join-Path $root "Tools\golden"
if (Test-Path $golden) {
  $cmps = @(
    @("cmp_phase3_default", "--phase3-demo"),
    @("cmp_phase3_horizon", "--phase3-demo --camera 0,3,0,0.62,0.05"),
    @("cmp_phase3_sun",     "--phase3-demo --no-clouds"),
    @("cmp_objects10k_csm", "--objects 10000 --csm --binning"),
    @("cmp_forward",        "--forward --phase3-demo")
  )
  foreach ($c in $cmps) {
    $g = Join-Path $golden "gold_$($c[0].Substring(4)).bmp"
    $out = & .\AcheronStudio.exe --frames 240 --deterministic --screenshot (Join-Path $logs "$($c[0]).bmp") --compare $g @($c[1] -split ' ') 2>&1 | Out-String
    $crc = $LASTEXITCODE
    Set-Content -Path (Join-Path $logs "$($c[0]).log") -Value $out -Encoding utf8
    $m = [regex]::Match($out, "IMAGE COMPARE: PSNR ([0-9.]+) dB, bad ([0-9.]+)%")
    if ($m.Success) {
      "{0,-18} rc={1} PSNR={2} dB bad={3}%{4}" -f $c[0], $crc, $m.Groups[1].Value, $m.Groups[2].Value, ($(if ($crc -eq 3) { " <-- WARN image regression" } else { "" }))
    } else {
      "{0,-18} rc={1} no IMAGE COMPARE line <-- WARN" -f $c[0], $crc
    }
  }
} else { "no Tools\golden dir; skipping image compares" }

# T17.1 forward / visibility-buffer parity: the same deterministic frame on both paths. The
# meshlet run writes the reference image, the forward run must match it within 0.5% of pixels.
# Features that only the meshlet path has (GTAO, contact shadows, local-light shadows, RT/GI/reflections) are off
# on both sides so the row measures the shading paths, not those passes.
$parityArgs = @('--phase3-demo', '--no-ao', '--no-contact-shadows', '--no-rt', '--no-restir', '--no-ssgi', '--no-hybrid-reflections', '--no-local-shadows')
$parityRef  = Join-Path $logs "parity_meshlet.bmp"
$parityFwd  = Join-Path $logs "parity_forward.bmp"
$null = & .\AcheronStudio.exe --frames 240 --deterministic --screenshot $parityRef @parityArgs 2>&1
$out = & .\AcheronStudio.exe --frames 240 --deterministic --forward --screenshot $parityFwd --compare $parityRef --tolerance 0.5 @parityArgs 2>&1 | Out-String
$prc = $LASTEXITCODE
Set-Content -Path (Join-Path $logs "cmp_forward_parity.log") -Value $out -Encoding utf8
$pm = [regex]::Match($out, "IMAGE COMPARE: PSNR ([0-9.]+) dB, bad ([0-9.]+)%")
$pbad = if ($pm.Success) { [double]$pm.Groups[2].Value } else { 100.0 }
# The editor also flags on its PSNR floor (60 dB); for a cross-path compare the pixel share is
# the criterion (step: within 2% of pixels; measured 0.163%, so the row holds it at 0.5%), so the row decides on bad% only.
$pbadFlag = -not $pm.Success -or $pbad -gt 0.5
if ($pbadFlag) { $fail++ }
if ($pm.Success) { "{0,-18} rc={1} PSNR={2} dB bad={3}%{4}" -f "cmp_forward_parity", $prc, $pm.Groups[1].Value, $pm.Groups[2].Value, ($(if ($pbadFlag) { " <-- FAIL" } else { "" })) }
else { "{0,-18} rc={1} no IMAGE COMPARE line <-- FAIL" -f "cmp_forward_parity", $prc }
} finally { if ($Share) { Exit-GpuLock $gpuTok } }

if ($fail -eq 0) { "VALIDATE_OK" } else { "VALIDATE_FAILED ($fail)" }
exit $fail
