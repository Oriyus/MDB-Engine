# Draws the parallax example textures into Examples/Assets/Textures/Parallax (tileable, 256 px): cobblestones as a
# height map (grey, white = high), its tangent-space normal map (OpenGL style: green = up the image) and a colour map.
# Used by Materials/cobblestone.mat (heightMap + parallax: parallax occlusion mapping) in Scenes/parallax.json.
#   powershell -ExecutionPolicy Bypass -File Tools/generate_parallax_textures.ps1
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot '..\Examples\Assets\Textures\Parallax'
New-Item -ItemType Directory -Force $out | Out-Null

$n = 256; $cells = 5
$rng = New-Object System.Random 11
$px = New-Object 'double[,]' $cells, $cells; $py = New-Object 'double[,]' $cells, $cells; $tone = New-Object 'double[,]' $cells, $cells
for ($j = 0; $j -lt $cells; $j++) { for ($i = 0; $i -lt $cells; $i++) {
    $px[$i, $j] = ($i + 0.2 + 0.6 * $rng.NextDouble()) / $cells; $py[$i, $j] = ($j + 0.2 + 0.6 * $rng.NextDouble()) / $cells
    $tone[$i, $j] = 0.8 + 0.4 * $rng.NextDouble() } }
$hgt = New-Object 'double[,]' $n, $n
$cell = New-Object 'int[,]' $n, $n
for ($y = 0; $y -lt $n; $y++) {
    for ($x = 0; $x -lt $n; $x++) {
        $u = ($x + 0.5) / $n; $v = ($y + 0.5) / $n
        $ci = [int][Math]::Floor($u * $cells); $cj = [int][Math]::Floor($v * $cells)
        $f1 = 9.0; $f2 = 9.0; $best = 0
        for ($dj = -1; $dj -le 1; $dj++) { for ($di = -1; $di -le 1; $di++) {
            $i = $ci + $di; $j = $cj + $dj
            $wi = (($i % $cells) + $cells) % $cells; $wj = (($j % $cells) + $cells) % $cells
            $ox = $px[$wi, $wj] + ($i - $wi) / $cells; $oy = $py[$wi, $wj] + ($j - $wj) / $cells     # wrapped: tileable
            $d = [Math]::Sqrt(($u - $ox) * ($u - $ox) + ($v - $oy) * ($v - $oy))
            if ($d -lt $f1) { $f2 = $f1; $f1 = $d; $best = $wj * $cells + $wi } elseif ($d -lt $f2) { $f2 = $d } } }
        $edge = ($f2 - $f1) * $cells                          # 0 on a joint, larger inside a stone
        $t = [Math]::Min(1.0, [Math]::Max(0.0, $edge - 0.05) / 0.3)   # a groove 0.05 of a cell wide, then the stone rounds up
        $h = [Math]::Sqrt($t * (2 - $t))                     # a rounded top
        $h *= 0.85 + 0.15 * [Math]::Sin($u * 61.0 + $v * 23.0) * [Math]::Sin($v * 47.0 - $u * 13.0)   # a little bumpy
        $hgt[$x, $y] = [Math]::Max(0.0, [Math]::Min(1.0, $h)); $cell[$x, $y] = $best
    }
}
$hb = New-Object System.Drawing.Bitmap $n, $n
$nb = New-Object System.Drawing.Bitmap $n, $n
$cb = New-Object System.Drawing.Bitmap $n, $n
$s = 6.0
for ($y = 0; $y -lt $n; $y++) {
    for ($x = 0; $x -lt $n; $x++) {
        $h = $hgt[$x, $y]
        $g = [int]($h * 255); $hb.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, $g, $g, $g))
        $dx = ($hgt[(($x + 1) % $n), $y] - $hgt[(($x + $n - 1) % $n), $y]) * $s
        $dy = ($hgt[$x, (($y + 1) % $n)] - $hgt[$x, (($y + $n - 1) % $n)]) * $s
        $nx = -$dx; $ny = $dy; $nz = 1.0                     # rows go down the image, green points up it
        $l = [Math]::Sqrt($nx * $nx + $ny * $ny + $nz * $nz)
        $nb.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, [int](($nx / $l * 0.5 + 0.5) * 255), [int](($ny / $l * 0.5 + 0.5) * 255), [int](($nz / $l * 0.5 + 0.5) * 255)))
        $c = $cell[$x, $y]; $k = $tone[($c % $cells), [int][Math]::Floor($c / $cells)]
        $joint = 1.0 - [Math]::Min(1.0, $h / 0.25)          # dark mortar in the joints
        $shade = $k * (0.75 + 0.25 * $h) * (1 - 0.55 * $joint)
        $nse = 0.92 + 0.08 * [Math]::Sin($x * 1.7 + $y * 0.9) * [Math]::Cos($y * 1.3 - $x * 0.4)
        $r = [int][Math]::Min(255, 150 * $shade * $nse); $gg = [int][Math]::Min(255, 142 * $shade * $nse); $b = [int][Math]::Min(255, 128 * $shade * $nse)
        $cb.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, $r, $gg, $b))
    }
}
$hb.Save((Join-Path $out 'cobble_height.png'), [System.Drawing.Imaging.ImageFormat]::Png); $hb.Dispose()
$nb.Save((Join-Path $out 'cobble_normal.png'), [System.Drawing.Imaging.ImageFormat]::Png); $nb.Dispose()
$cb.Save((Join-Path $out 'cobble_color.png'), [System.Drawing.Imaging.ImageFormat]::Png); $cb.Dispose()
Write-Host "Parallax/cobble_height.png, cobble_normal.png, cobble_color.png"
