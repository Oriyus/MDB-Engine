# Writes Examples/Assets/Models/MorphHead/morph_head.gltf + .bin: a round head with blend shapes (glTF morph targets)
# for the mouth and cheeks, eyes as a second mesh without targets, and two clips animating the weights.
# Deterministic: run it again to rebuild the same files.
#   Targets: open (jaw), wide (lips stretched), round (O / U), smile, puff (cheeks), closed (lips pressed: M B P)
#   Clips:   Talk (2 s, the jaw and lips moving), Smile (1 s, smile rising)
param([string]$Out = "$PSScriptRoot/../Examples/Assets/Models/MorphHead")
$ErrorActionPreference = "Stop"
$inv = [System.Globalization.CultureInfo]::InvariantCulture
New-Item -ItemType Directory -Force $Out | Out-Null

$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
$views = New-Object System.Collections.ArrayList
$accessors = New-Object System.Collections.ArrayList

function Align4 { while ($ms.Length % 4 -ne 0) { $bw.Write([byte]0) } }
# A float accessor of vec3s (with min / max) from a flat list
function AddVec3([double[]]$v, [bool]$withMinMax = $true) {
    Align4
    $off = $ms.Length
    $mn = @(1e9, 1e9, 1e9); $mx = @(-1e9, -1e9, -1e9)
    for ($i = 0; $i -lt $v.Length; $i++) {
        $bw.Write([single]$v[$i])
        $c = $i % 3
        if ($v[$i] -lt $mn[$c]) { $mn[$c] = $v[$i] }
        if ($v[$i] -gt $mx[$c]) { $mx[$c] = $v[$i] }
    }
    [void]$views.Add(@{ buffer = 0; byteOffset = [int]$off; byteLength = [int]($ms.Length - $off) })
    $a = @{ bufferView = $views.Count - 1; componentType = 5126; count = [int]($v.Length / 3); type = "VEC3" }
    if ($withMinMax) { $a.min = @([single]$mn[0], [single]$mn[1], [single]$mn[2]); $a.max = @([single]$mx[0], [single]$mx[1], [single]$mx[2]) }
    [void]$accessors.Add($a)
    return $accessors.Count - 1
}
function AddScalars([double[]]$v, [bool]$withMinMax) {
    Align4
    $off = $ms.Length
    foreach ($x in $v) { $bw.Write([single]$x) }
    [void]$views.Add(@{ buffer = 0; byteOffset = [int]$off; byteLength = [int]($ms.Length - $off) })
    $a = @{ bufferView = $views.Count - 1; componentType = 5126; count = $v.Length; type = "SCALAR" }
    if ($withMinMax) { $a.min = @([single]($v | Measure-Object -Minimum).Minimum); $a.max = @([single]($v | Measure-Object -Maximum).Maximum) }
    [void]$accessors.Add($a)
    return $accessors.Count - 1
}
function AddIndices([int[]]$v) {
    Align4
    $off = $ms.Length
    foreach ($x in $v) { $bw.Write([uint32]$x) }
    [void]$views.Add(@{ buffer = 0; byteOffset = [int]$off; byteLength = [int]($ms.Length - $off) })
    [void]$accessors.Add(@{ bufferView = $views.Count - 1; componentType = 5125; count = $v.Length; type = "SCALAR" })
    return $accessors.Count - 1
}

# A UV sphere (centre c, radius r, scale sx / sy / sz): positions, normals, indices
function Sphere([double]$cx, [double]$cy, [double]$cz, [double]$r, [double]$sx, [double]$sy, [double]$sz, [int]$rings, [int]$segs, [int]$base) {
    $p = New-Object System.Collections.Generic.List[double]
    $n = New-Object System.Collections.Generic.List[double]
    $idx = New-Object System.Collections.Generic.List[int]
    for ($i = 0; $i -le $rings; $i++) {
        $th = [Math]::PI * $i / $rings
        for ($j = 0; $j -le $segs; $j++) {
            $ph = 2 * [Math]::PI * $j / $segs
            $x = [Math]::Sin($th) * [Math]::Sin($ph); $y = [Math]::Cos($th); $z = [Math]::Sin($th) * [Math]::Cos($ph)
            $p.Add($cx + $x * $r * $sx); $p.Add($cy + $y * $r * $sy); $p.Add($cz + $z * $r * $sz)
            $nx = $x / $sx; $ny = $y / $sy; $nz = $z / $sz
            $l = [Math]::Sqrt($nx * $nx + $ny * $ny + $nz * $nz)
            $n.Add($nx / $l); $n.Add($ny / $l); $n.Add($nz / $l)
        }
    }
    for ($i = 0; $i -lt $rings; $i++) {
        for ($j = 0; $j -lt $segs; $j++) {
            $a = $base + $i * ($segs + 1) + $j; $b = $a + $segs + 1
            $idx.Add($a); $idx.Add($b); $idx.Add($a + 1)
            $idx.Add($a + 1); $idx.Add($b); $idx.Add($b + 1)
        }
    }
    return @{ P = $p; N = $n; I = $idx }
}

# ---- the head: slightly taller than wide, facing +Z, origin at its base
$head = Sphere 0 0.55 0 0.5 0.9 1.1 0.95 40 56 0
$P = $head.P.ToArray(); $N = $head.N.ToArray()
$count = $P.Length / 3
$mouthY = 0.36; $mouthZ = 0.45
$targets = @("open", "wide", "round", "smile", "puff", "closed")
$deltas = @{}
foreach ($t in $targets) { $deltas[$t] = New-Object double[] ($count * 3) }
function Falloff($d, $r) { if ($d -ge $r) { return 0.0 } $k = 1 - $d / $r; return $k * $k * (3 - 2 * $k) }
for ($v = 0; $v -lt $count; $v++) {
    $x = $P[3 * $v]; $y = $P[3 * $v + 1]; $z = $P[3 * $v + 2]
    if ($z -lt 0.05) { continue }
    $dm = [Math]::Sqrt($x * $x * 0.6 + ($y - $mouthY) * ($y - $mouthY) + 0.0)
    $f = Falloff $dm 0.2
    $sx = [Math]::Sign($x); $ax = [Math]::Min([Math]::Abs($x) / 0.12, 1.0)
    $below = if ($y -lt $mouthY) { 1.0 } else { 0.15 }
    # open: the jaw drops (most below the mouth line, the chin with it)
    $fj = if ($y -lt $mouthY) { Falloff ([Math]::Abs($x) * 0.8) 0.3 } else { $f * 0.2 }
    $deltas["open"][3 * $v + 1] = -0.11 * $fj * $below
    $deltas["open"][3 * $v + 2] = -0.02 * $fj * $below
    # wide: lips stretched sideways
    $deltas["wide"][3 * $v] = 0.05 * $f * $sx * $ax
    $deltas["wide"][3 * $v + 1] = 0.006 * $f
    # round: lips pulled in and pushed forward
    $deltas["round"][3 * $v] = -0.045 * $f * $sx * $ax
    $deltas["round"][3 * $v + 2] = 0.05 * $f
    # smile: the corners up and out
    $deltas["smile"][3 * $v] = 0.02 * $f * $sx * $ax
    $deltas["smile"][3 * $v + 1] = 0.05 * $f * $ax
    # closed: lips pressed (towards the mouth line, a little in)
    $deltas["closed"][3 * $v + 1] = -0.025 * $f * [Math]::Sign($y - $mouthY) * [Math]::Min([Math]::Abs($y - $mouthY) / 0.04, 1.0)
    $deltas["closed"][3 * $v + 2] = -0.01 * $f
    # puff: the cheeks out along the normal
    $fc = [Math]::Max((Falloff ([Math]::Sqrt(($x - 0.25) * ($x - 0.25) + ($y - 0.42) * ($y - 0.42) + ($z - 0.32) * ($z - 0.32))) 0.18),
                      (Falloff ([Math]::Sqrt(($x + 0.25) * ($x + 0.25) + ($y - 0.42) * ($y - 0.42) + ($z - 0.32) * ($z - 0.32))) 0.18))
    for ($c = 0; $c -lt 3; $c++) { $deltas["puff"][3 * $v + $c] = 0.06 * $fc * $N[3 * $v + $c] }
}
$headPos = AddVec3 $P
$headNrm = AddVec3 $N $false
$headIdx = AddIndices $head.I.ToArray()
$targetAcc = @()
foreach ($t in $targets) { $targetAcc += @{ POSITION = (AddVec3 $deltas[$t]) } }

# ---- the eyes: two small dark spheres, one mesh without targets
$e1 = Sphere -0.15 0.68 0.4 0.055 1 1 0.6 10 14 0
$e2 = Sphere 0.15 0.68 0.4 0.055 1 1 0.6 10 14 ($e1.P.Count / 3)
$eyeP = $e1.P.ToArray() + $e2.P.ToArray()
$eyeN = $e1.N.ToArray() + $e2.N.ToArray()
$eyeI = $e1.I.ToArray() + $e2.I.ToArray()
$eyePos = AddVec3 $eyeP
$eyeNrm = AddVec3 $eyeN $false
$eyeIdx = AddIndices $eyeI

# ---- clips: weights of all six targets per key
function WeightsClip($times, $rows) {
    $flat = @(); foreach ($r in $rows) { $flat += $r }
    return @{ In = (AddScalars $times $true); Out = (AddScalars $flat $false) }
}
#                      open  wide round smile puff closed
$talk = WeightsClip @(0.0, 0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0) @(
    @(0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
    @(0.9, 0.2, 0.0, 0.0, 0.0, 0.0),
    @(0.2, 0.0, 0.0, 0.0, 0.0, 1.0),
    @(0.5, 0.0, 0.8, 0.0, 0.0, 0.0),
    @(0.3, 0.9, 0.0, 0.0, 0.0, 0.0),
    @(1.0, 0.0, 0.0, 0.0, 0.0, 0.0),
    @(0.1, 0.0, 0.0, 0.0, 0.6, 0.0),
    @(0.6, 0.3, 0.3, 0.0, 0.0, 0.0),
    @(0.0, 0.0, 0.0, 0.0, 0.0, 0.0))
$smile = WeightsClip @(0.0, 0.5, 1.0) @(
    @(0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
    @(0.0, 0.0, 0.0, 1.0, 0.0, 0.0),
    @(0.0, 0.0, 0.0, 1.0, 0.0, 0.0))

$bw.Flush()
$bytes = $ms.ToArray()
[System.IO.File]::WriteAllBytes((Join-Path $Out "morph_head.bin"), $bytes)

$gltf = [ordered]@{
    asset = @{ version = "2.0"; generator = "MDB Engine Tools/generate_morph_head.ps1" }
    scene = 0
    scenes = @(@{ nodes = @(0, 1) })
    nodes = @(
        [ordered]@{ name = "Head"; mesh = 0 },
        [ordered]@{ name = "Eyes"; mesh = 1 })
    meshes = @(
        [ordered]@{ name = "Head"; weights = @(0, 0, 0, 0, 0, 0); extras = @{ targetNames = $targets }
            primitives = @(@{ attributes = @{ POSITION = $headPos; NORMAL = $headNrm }; indices = $headIdx; material = 0; targets = $targetAcc }) },
        [ordered]@{ name = "Eyes"; primitives = @(@{ attributes = @{ POSITION = $eyePos; NORMAL = $eyeNrm }; indices = $eyeIdx; material = 1 }) })
    materials = @(
        @{ name = "Skin"; pbrMetallicRoughness = @{ baseColorFactor = @(0.85, 0.55, 0.42, 1.0); metallicFactor = 0.0; roughnessFactor = 0.6 } },
        @{ name = "Eye"; pbrMetallicRoughness = @{ baseColorFactor = @(0.02, 0.02, 0.03, 1.0); metallicFactor = 0.0; roughnessFactor = 0.2 } })
    animations = @(
        @{ name = "Talk"; channels = @(@{ sampler = 0; target = @{ node = 0; path = "weights" } })
           samplers = @(@{ input = $talk.In; output = $talk.Out; interpolation = "LINEAR" }) },
        @{ name = "Smile"; channels = @(@{ sampler = 0; target = @{ node = 0; path = "weights" } })
           samplers = @(@{ input = $smile.In; output = $smile.Out; interpolation = "LINEAR" }) })
    buffers = @(@{ uri = "morph_head.bin"; byteLength = $bytes.Length })
    bufferViews = $views
    accessors = $accessors
}
$json = $gltf | ConvertTo-Json -Depth 20
[System.IO.File]::WriteAllText((Join-Path $Out "morph_head.gltf"), $json, (New-Object System.Text.UTF8Encoding($false)))
Write-Host "Wrote morph_head.gltf ($count head vertices, $($targets.Count) targets, $($bytes.Length) bytes of data)"
