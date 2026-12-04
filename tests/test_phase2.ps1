Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = Join-Path (Get-Location) "build\alifz.exe"
$dir = Join-Path (Get-Location) "test_data\p2"
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $dir | Out-Null
$script:failed = 0

function Check($name, $ok) {
    if ($ok) { Write-Host "PASS  $name" }
    else { Write-Host "FAIL  $name"; $script:failed++ }
}

function Same($a, $b) {
    fc.exe /b $a $b | Out-Null
    return $LASTEXITCODE -eq 0
}

function Run($mode, $in, $out, $t) {
    Remove-Item $out -Force -ErrorAction SilentlyContinue
    & $exe $mode $in $out -t $t 2>&1 | Out-Null
    return $LASTEXITCODE -eq 0
}

$random = New-Object byte[] 5300000
(New-Object System.Random 7).NextBytes($random)
[IO.File]::WriteAllBytes("$dir\random.bin", $random)
[IO.File]::WriteAllText("$dir\text.txt", ("Operating system parallel compressor. " * 400000))
[IO.File]::WriteAllText("$dir\empty.txt", "")

foreach ($name in "text.txt", "random.bin", "empty.txt") {
    $src = "$dir\$name"
    $ok = (Run c $src "$src.1.alifz" 1) -and (Run c $src "$src.8.alifz" 8)
    Check "1 and 8 threads give identical archive: $name" ($ok -and (Same "$src.1.alifz" "$src.8.alifz"))
    $ok = (Run d "$src.8.alifz" "$src.out8" 8) -and (Run d "$src.8.alifz" "$src.out1" 1)
    Check "round trip: $name" ($ok -and (Same $src "$src.out8") -and (Same $src "$src.out1"))
}

$bad = 0
foreach ($i in 1..30) {
    $ok = (Run c "$dir\text.txt" "$dir\loop.alifz" 12) -and (Same "$dir\text.txt.1.alifz" "$dir\loop.alifz")
    if (-not $ok) { $bad++ }
}
Check "30 repeated runs with 12 threads" ($bad -eq 0)

$bytes = [IO.File]::ReadAllBytes("$dir\random.bin.8.alifz")
$bytes[2000000] = $bytes[2000000] -bxor 255
[IO.File]::WriteAllBytes("$dir\bad.alifz", $bytes)
$ok = Run d "$dir\bad.alifz" "$dir\bad.out" 8
Check "detects corruption with 8 threads" ((-not $ok) -and -not (Test-Path "$dir\bad.out"))

[IO.File]::WriteAllBytes("$dir\short.alifz", [byte[]]$bytes[0..1500000])
$ok = Run d "$dir\short.alifz" "$dir\short.out" 8
Check "detects truncated file" ((-not $ok) -and -not (Test-Path "$dir\short.out"))

Check "rejects 0 threads" (-not (Run c "$dir\text.txt" "$dir\x.alifz" 0))
Check "rejects 99 threads" (-not (Run c "$dir\text.txt" "$dir\x.alifz" 99))

Write-Host "Failed tests: $script:failed"