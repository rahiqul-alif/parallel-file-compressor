Add-Type -AssemblyName System.Drawing
Set-Location (Split-Path $PSScriptRoot -Parent)
New-Item -ItemType Directory -Force assets | Out-Null

function New-IconImage([int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.TextRenderingHint = 'AntiAliasGridFit'
    $g.Clear([System.Drawing.Color]::Transparent)
    $s = $size / 256.0

    $margin = 8 * $s; $side = $size - 2 * $margin; $r = 52 * $s
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $path.AddArc($margin, $margin, 2 * $r, 2 * $r, 180, 90)
    $path.AddArc($margin + $side - 2 * $r, $margin, 2 * $r, 2 * $r, 270, 90)
    $path.AddArc($margin + $side - 2 * $r, $margin + $side - 2 * $r, 2 * $r, 2 * $r, 0, 90)
    $path.AddArc($margin, $margin + $side - 2 * $r, 2 * $r, 2 * $r, 90, 90)
    $path.CloseFigure()
    $area = New-Object System.Drawing.Rectangle(0, 0, $size, $size)
    $back = New-Object System.Drawing.Drawing2D.LinearGradientBrush($area,
        [System.Drawing.Color]::FromArgb(255, 76, 141, 255),
        [System.Drawing.Color]::FromArgb(255, 28, 52, 140), [single]45)
    $g.FillPath($back, $path)

    $P = { param($x, $y) New-Object System.Drawing.PointF([single]($x * $s), [single]($y * $s)) }
    $white = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::White)
    $fold  = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 190, 208, 245))
    $sun   = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 255, 184, 77))
    $hill  = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 44, 96, 210))
    $mint  = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 61, 204, 135))

    # page with a folded corner
    $g.FillPolygon($white, [System.Drawing.PointF[]]@((& $P 76 72), (& $P 152 72), (& $P 180 100), (& $P 180 184), (& $P 76 184)))
    $g.FillPolygon($fold, [System.Drawing.PointF[]]@((& $P 152 72), (& $P 152 100), (& $P 180 100)))
    # the letter A on the page
    $font = New-Object System.Drawing.Font("Segoe UI", [single](88 * $s), [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
    $format = New-Object System.Drawing.StringFormat
    $format.Alignment = 'Center'; $format.LineAlignment = 'Center'
    $g.DrawString("A", $font, $hill, (New-Object System.Drawing.RectangleF([single](76 * $s), [single](92 * $s), [single](104 * $s), [single](92 * $s))), $format)    # two arrows squeezing the page
    $g.FillPolygon($white, [System.Drawing.PointF[]]@((& $P 100 34), (& $P 156 34), (& $P 128 62)))
    $g.FillPolygon($mint,  [System.Drawing.PointF[]]@((& $P 100 222), (& $P 156 222), (& $P 128 194)))
    $g.Dispose()

    $ms = New-Object IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    if ($size -eq 256) { [IO.File]::WriteAllBytes("$PWD\assets\icon-256.png", $ms.ToArray()) }
    $bmp.Dispose()
    return , $ms.ToArray()
}

$sizes = 256, 64, 48, 32, 16
$images = New-Object System.Collections.ArrayList
foreach ($z in $sizes) { [void]$images.Add((New-IconImage $z)) }

$out = New-Object IO.MemoryStream
$w = New-Object IO.BinaryWriter($out)
$w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $length = $images[$i].Length
    $dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
    $w.Write([byte]$dim); $w.Write([byte]$dim); $w.Write([byte]0); $w.Write([byte]0)
    $w.Write([uint16]1); $w.Write([uint16]32); $w.Write([uint32]$length); $w.Write([uint32]$offset)
    $offset += $length
}
foreach ($image in $images) { $w.Write([byte[]]$image) }
$w.Flush()
[IO.File]::WriteAllBytes("$PWD\assets\app.ico", $out.ToArray())
Write-Host "Icon written: assets\app.ico"