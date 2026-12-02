# Writes Examples/Assets/Scenes/interiors.json: a dense interior for measuring occlusion culling. An 8 x 8 grid of
# 8 m rooms (village kit walls, a doorway in the middle of every inner wall, one slab of floor and ceiling), each with
# about 25 props (barrels, crates, spheres, BoomBox models, rubble) and an unshadowed lamp. The "Tour" camera runs
# Scripts/interiors_tour.lua: down the rows of rooms through the doorways, looking around.
# Deterministic (fixed seed).
#   powershell -ExecutionPolicy Bypass -File Tools/generate_interiors.ps1
$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot '..\Examples\Assets\Scenes\interiors.json'
$inv = [System.Globalization.CultureInfo]::InvariantCulture
$rng = New-Object System.Random 20261202
function F([double]$v) { return $v.ToString('0.###', $inv) }
function V($a, $b, $c) { return "[$(F $a), $(F $b), $(F $c)]" }

$ents = New-Object System.Collections.Generic.List[string]
function Add-Mesh($name, $geometry, $pos, $rotY, $scale, $extra = '') {
    $script:ents.Add("{ `"name`": `"$name`", `"transform`": { `"position`": $pos, `"rotation`": [0, $(F $rotY), 0], `"scale`": $scale }, " +
        "`"meshRenderer`": { `"geometry`": `"$geometry`", `"localOffset`": [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1], `"alphaMode`": `"opaque`", `"alphaCutoff`": 0.5, `"opacity`": 1, `"castShadows`": true, `"static`": true, `"useModelMaterials`": true$extra } }")
}

$N = 8; $R = 8.0; $H = 3.0
$half = $N * $R / 2
# Floor and ceiling: one box each (the ceiling's underside is what the camera sees)
Add-Mesh 'Floor' 'cube' (V 0 -0.1 0) 0 (V ($N * $R) 0.2 ($N * $R)) ', "materials": ["Materials/Terrain/earth.mat"]'
Add-Mesh 'Ceiling' 'cube' (V 0 ($H + 0.1) 0) 0 (V ($N * $R) 0.2 ($N * $R))

# Walls on every grid line: 4 modules of 2 m per room side; inner walls have the doorway in the third module
# (centre at +1 m), so a line 1 m off each row's centre passes every doorway of that row
for ($line = 0; $line -le $N; $line++) {
    $c = -$half + $line * $R
    $outer = $line -eq 0 -or $line -eq $N
    for ($room = 0; $room -lt $N; $room++) {
        $base = -$half + $room * $R
        for ($m = 0; $m -lt 4; $m++) {
            $along = $base + 1 + $m * 2
            $kind = if (-not $outer -and $m -eq 2) { 'wall_door' } else { 'wall' }
            Add-Mesh 'Wall' "model:Models/Village/$kind.gltf" (V $along 0 $c) 0 (V 1 1 1)           # along X (a line of constant z)
            Add-Mesh 'Wall' "model:Models/Village/$kind.gltf" (V $c 0 $along) ([Math]::PI / 2) (V 1 1 1)   # along Z
        }
    }
}

# Props: kept out of the 2 m strip through each row's doorways (the tour's path)
$props = @(
    @{ n = 'Barrel'; g = 'model:Models/Village/barrel.gltf'; w = 5; s = 1.0 },
    @{ n = 'Crate'; g = 'model:Models/Village/crate.gltf'; w = 4; s = 1.0 },
    @{ n = 'Broken Crate'; g = 'model:Models/Village/crate_broken.gltf'; w = 2; s = 1.0 },
    @{ n = 'Rubble'; g = 'model:Models/Village/rubble.gltf'; w = 2; s = 1.0 },
    @{ n = 'BoomBox'; g = 'model'; w = 3; s = 0.5 },
    @{ n = 'Ball'; g = 'sphere'; w = 4; s = 0.6 }
)
$total = 0; foreach ($p in $props) { $total += $p.w }
for ($i = 0; $i -lt $N; $i++) {
    for ($j = 0; $j -lt $N; $j++) {
        $cx = -$half + ($i + 0.5) * $R; $cz = -$half + ($j + 0.5) * $R
        for ($k = 0; $k -lt 25; $k++) {
            $x = $cx + ($rng.NextDouble() - 0.5) * ($R - 1.4)
            $z = $cz + ($rng.NextDouble() - 0.5) * ($R - 1.4)
            if ([Math]::Abs($z - ($cz + 1)) -lt 1.1 -or [Math]::Abs($x - ($cx + 1)) -lt 1.1) { $k--; continue }
            $pick = $rng.Next($total); $p = $null
            foreach ($q in $props) { if ($pick -lt $q.w) { $p = $q; break }; $pick -= $q.w }
            $y = 0; $extra = ''
            if ($p.n -eq 'Ball') { $y = $p.s / 2; $extra = ', "materials": ["Materials/gold.mat"]' }
            if ($p.n -eq 'BoomBox') { $y = 0.25 }
            Add-Mesh $p.n $p.g (V $x $y $z) ($rng.NextDouble() * 6.283) (V $p.s $p.s $p.s) $extra
        }
        $ents.Add("{ `"name`": `"Lamp`", `"transform`": { `"position`": $(V $cx 2.6 $cz), `"rotation`": [0, 0, 0], `"scale`": [1, 1, 1] }, " +
            "`"pointLight`": { `"color`": [1, 0.82, 0.6], `"intensity`": 2.5, `"range`": 7, `"castShadows`": false } }")
    }
}
$ents.Add("{ `"name`": `"Tour`", `"transform`": { `"position`": $(V (-$half + 1.5) 1.7 (-$half + 3.5 * $R + 1)), `"rotation`": [0, -1.5708, 0], `"scale`": [1, 1, 1] }, " +
    "`"camera`": { `"fov`": 60, `"near`": 0.1, `"far`": 200, `"primary`": true }, `"script`": { `"path`": `"Scripts/interiors_tour.lua`" } }")

$settings = '{ "environment": { "intensity": 0.15, "showSky": true }, "shadows": { "enabled": true }, ' +
    '"camera": { "position": [0, 70, 60], "yaw": -90, "pitch": -50, "focusDistance": 90 } }'
$json = "{`n`"version`": 3,`n`"settings`": $settings,`n`"entities`": [`n  " + ($ents -join ",`n  ") + "`n]`n}`n"
[System.IO.File]::WriteAllText($out, $json, (New-Object System.Text.UTF8Encoding $false))
Write-Host "interiors.json: $($ents.Count) entities"
