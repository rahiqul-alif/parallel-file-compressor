Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = "$PWD\build\alifz.exe"
$dir = "$PWD\test_data\p4"
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $dir | Out-Null
$script:failed = 0

function Check($name, $ok) {
    if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:failed++ }
}
function Run($mode, $from, $to, $t) {
    & $exe $mode $from $to -t $t 2>&1 | Out-Null
    return $LASTEXITCODE -eq 0
}
function Same($a, $b) {
    return (Test-Path $b) -and (Get-FileHash $a).Hash -eq (Get-FileHash $b).Hash
}
function New-Bmp($path, $w, $h, $bits, $sign) {
    $bpp = $bits / 8
    $stride = [int][math]::Floor(($w * $bits + 31) / 32) * 4
    $size = 54 + $stride * $h + 5
    $data = New-Object byte[] $size
    $m = New-Object IO.MemoryStream(, $data)
    $o = New-Object IO.BinaryWriter($m)
    $o.Write([byte[]](66, 77)); $o.Write([int]$size); $o.Write([int]0); $o.Write([int]54)
    $o.Write([int]40); $o.Write([int]$w); $o.Write([int]($h * $sign))
    $o.Write([int16]1); $o.Write([int16]$bits); $o.Flush()
    $rnd = New-Object System.Random 5
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            for ($c = 0; $c -lt $bpp; $c++) {
                $data[54 + $y * $stride + $x * $bpp + $c] = (($x -shr 2) + ($y -shr 1) + $c * 40 + $rnd.Next(4)) -band 255
            }
        }
    }
    [IO.File]::WriteAllBytes($path, $data)
}

Write-Host "Creating test images..."
New-Bmp "$dir\rgb.bmp" 901 500 24 1
New-Bmp "$dir\rgba.bmp" 600 480 32 1
New-Bmp "$dir\topdown.bmp" 333 200 24 -1

foreach ($n in "rgb", "rgba", "topdown") {
    $src = "$dir\$n.bmp"
    $ok = (Run c $src "$dir\$n.1.alifp" 1) -and (Run c $src "$dir\$n.alifp" 12)
    Check "1 and 12 threads give identical .alifp: $n" ($ok -and (Same "$dir\$n.1.alifp" "$dir\$n.alifp"))
    $ok = Run d "$dir\$n.alifp" "$dir\$n.out.bmp" 12
    Check "exact round trip: $n" ($ok -and (Same $src "$dir\$n.out.bmp"))
    if (Run c $src "$dir\$n.alifz" 12) {
        Write-Host "      original $((Get-Item $src).Length)  .alifz $((Get-Item "$dir\$n.alifz").Length)  .alifp $((Get-Item "$dir\$n.alifp").Length)"
    }
}

[IO.File]::WriteAllText("$dir\note.bmp", ("not an image " * 100))
Check "rejects a fake BMP" (-not (Run c "$dir\note.bmp" "$dir\note.alifp" 4))

$bytes = [IO.File]::ReadAllBytes("$dir\rgb.alifp")
$i = [int]($bytes.Length / 2)
$bytes[$i] = $bytes[$i] -bxor 255
[IO.File]::WriteAllBytes("$dir\bad.alifp", $bytes)
$ok = Run d "$dir\bad.alifp" "$dir\bad.bmp" 8
Check "detects corrupted image" ((-not $ok) -and -not (Test-Path "$dir\bad.bmp"))

Write-Host "Failed tests: $script:failed"