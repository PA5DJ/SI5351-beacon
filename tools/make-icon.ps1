# Draws the program icon (Morse dah-dit-dah on a blue tile, an arc above it) and writes src\SI5351Beacon\SI5351Beacon.ico
# with PNG images of 16..256 px. Run again after changing the drawing.
Add-Type -AssemblyName System.Drawing
$out = Join-Path $PSScriptRoot '..\src\SI5351Beacon\SI5351Beacon.ico'
$sizes = 16, 24, 32, 48, 64, 128, 256
$pngs = foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([System.Drawing.Color]::Transparent)
    $r = [single]($s * 0.18)
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $w = [single]($s - 1)
    $path.AddArc(0, 0, 2 * $r, 2 * $r, 180, 90)
    $path.AddArc($w - 2 * $r, 0, 2 * $r, 2 * $r, 270, 90)
    $path.AddArc($w - 2 * $r, $w - 2 * $r, 2 * $r, 2 * $r, 0, 90)
    $path.AddArc(0, $w - 2 * $r, 2 * $r, 2 * $r, 90, 90)
    $path.CloseFigure()
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush (New-Object System.Drawing.Point 0, 0), (New-Object System.Drawing.Point 0, $s), ([System.Drawing.Color]::FromArgb(40, 110, 200)), ([System.Drawing.Color]::FromArgb(20, 55, 120))
    $g.FillPath($brush, $path)
    $gold = [System.Drawing.Color]::FromArgb(255, 200, 60)
    $bar = New-Object System.Drawing.SolidBrush $gold
    # dah dit dah: 3 + 1 + 1 + 1 + 3 units wide
    $u = ($s * 0.64) / 9; $x = $s * 0.18; $h = [Math]::Max(2, $s * 0.16); $y = $s * 0.62
    foreach ($w in 3, 1, 3) {
        $g.FillRectangle($bar, [single]$x, [single]$y, [single]($w * $u), [single]$h)
        $x += ($w + 1) * $u
    }
    # radio waves above the bars
    $pen = New-Object System.Drawing.Pen $gold, ([single][Math]::Max(1.2, $s * 0.06))
    $cx = $s / 2; $cy = $s * 0.52
    foreach ($r in 0.16, 0.3) {
        $rr = $s * $r
        $g.DrawArc($pen, [single]($cx - $rr), [single]($cy - $rr), [single](2 * $rr), [single](2 * $rr), 225, 90)
    }
    $g.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    , $ms.ToArray()
}
$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter $fs
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $s = $sizes[$i]; $d = $pngs[$i]
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))
    $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32)
    $bw.Write([uint32]$d.Length); $bw.Write([uint32]$offset)
    $offset += $d.Length
}
foreach ($d in $pngs) { $bw.Write($d) }
$bw.Close()
Write-Host "Written: $out"
