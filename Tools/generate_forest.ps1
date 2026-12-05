# Writes Examples/Assets/Scenes/forest.json: a big forest for impostors (Renderer/Impostor). 2400 village-kit trees
# (pine, pine_tall, oak, oak_wide; Wind 1, Static) scattered over 300 x 300 m with a clearing in the middle, each drawn
# as its impostor card from 45 m on (meshRenderer impostorDistance). The "Flyover" camera runs Scripts/forest_flyover.lua:
# a slow circle over the treetops, looking out across the forest. Deterministic (fixed seed).
#   powershell -ExecutionPolicy Bypass -File Tools/generate_forest.ps1
$ErrorActionPreference = 'Stop'
$out = Join-Path $PSScriptRoot '..\Examples\Assets\Scenes\forest.json'
$inv = [System.Globalization.CultureInfo]::InvariantCulture
$rng = New-Object System.Random 20261205
function F([double]$v) { return $v.ToString('0.###', $inv) }
function V($a, $b, $c) { return "[$(F $a), $(F $b), $(F $c)]" }

$ents = New-Object System.Collections.Generic.List[string]
$ents.Add("{ `"name`": `"Ground`", `"transform`": { `"position`": [0, -0.1, 0], `"rotation`": [0, 0, 0], `"scale`": [320, 0.2, 320] }, " +
    "`"meshRenderer`": { `"geometry`": `"cube`", `"localOffset`": [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1], `"alphaMode`": `"opaque`", `"alphaCutoff`": 0.5, `"opacity`": 1, `"castShadows`": false, `"static`": true, `"useModelMaterials`": true, `"materials`": [`"Materials/forest_floor.mat`"] } }")

$kinds = @(
    @{ n = 'Pine'; g = 'pine'; w = 4 }, @{ n = 'Tall Pine'; g = 'pine_tall'; w = 2 },
    @{ n = 'Oak'; g = 'oak'; w = 3 }, @{ n = 'Wide Oak'; g = 'oak_wide'; w = 1 }
)
$total = 0; foreach ($k in $kinds) { $total += $k.w }
# Trees on a jittered 6 m grid (no two closer than about 2.5 m), none in the 30 m clearing round the middle
$placed = 0
for ($gx = -25; $gx -lt 25; $gx++) {
    for ($gz = -25; $gz -lt 25; $gz++) {
        $x = ($gx + 0.5) * 6 + ($rng.NextDouble() - 0.5) * 3.5
        $z = ($gz + 0.5) * 6 + ($rng.NextDouble() - 0.5) * 3.5
        $pick = $rng.Next($total); $k = $null
        foreach ($q in $kinds) { if ($pick -lt $q.w) { $k = $q; break }; $pick -= $q.w }
        $s = 0.8 + $rng.NextDouble() * 0.45
        $ry = $rng.NextDouble() * 6.283
        if ([Math]::Sqrt($x * $x + $z * $z) -lt 15) { continue }
        $ents.Add("{ `"name`": `"$($k.n)`", `"transform`": { `"position`": $(V $x 0 $z), `"rotation`": [0, $(F $ry), 0], `"scale`": $(V $s $s $s) }, " +
            "`"meshRenderer`": { `"geometry`": `"model:Models/Village/$($k.g).gltf`", `"localOffset`": [1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1], `"alphaMode`": `"opaque`", `"alphaCutoff`": 0.5, `"opacity`": 1, `"castShadows`": true, `"static`": true, `"useModelMaterials`": true, `"wind`": 1, `"impostorDistance`": 45 } }")
        $placed++
    }
}
$ents.Add("{ `"name`": `"Sun`", `"transform`": { `"position`": [0, 20, 0], `"rotation`": [-0.75, 2.4, 0], `"scale`": [1, 1, 1] }, " +
    "`"directionalLight`": { `"color`": [1, 0.93, 0.82], `"intensity`": 3, `"castShadows`": true } }")
$ents.Add("{ `"name`": `"Flyover`", `"transform`": { `"position`": [0, 22, -40], `"rotation`": [-0.2, 3.1416, 0], `"scale`": [1, 1, 1] }, " +
    "`"camera`": { `"fov`": 55, `"near`": 0.3, `"far`": 600, `"primary`": true }, `"script`": { `"path`": `"Scripts/forest_flyover.lua`" } }")

$settings = '{ "environment": { "intensity": 1.0, "showSky": true }, "shadows": { "enabled": true, "shadowDistance": 120 }, ' +
    '"wind": { "direction": 35.0, "speed": 1.0, "strength": 0.8 }, ' +
    '"camera": { "position": [0, 30, 80], "yaw": -90, "pitch": -20, "focusDistance": 60 } }'
$json = "{`n`"version`": 3,`n`"settings`": $settings,`n`"entities`": [`n  " + ($ents -join ",`n  ") + "`n]`n}`n"
[System.IO.File]::WriteAllText($out, $json, (New-Object System.Text.UTF8Encoding $false))
Write-Host "forest.json: $placed trees, $($ents.Count) entities"
