Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = Join-Path (Get-Location) "build\alifz.exe"
if (-not (Test-Path $exe)) { Write-Host "Build first: .\build.bat"; exit 1 }

$dir = Join-Path (Get-Location) "test_data\p1"
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $dir | Out-Null
$script:failed = 0

function Check($name, $ok) {
    if ($ok) { Write-Host "PASS  $name" }
    else { Write-Host "FAIL  $name"; $script:failed++ }
}

function New-RandomFile($path, $size) {
    $bytes = New-Object byte[] $size
    (New-Object System.Random 42).NextBytes($bytes)
    [IO.File]::WriteAllBytes($path, $bytes)
}

[IO.File]::WriteAllText("$dir\text.txt", ("Operating system parallel compressor. " * 200000))
New-RandomFile "$dir\random.bin" 3000000
New-RandomFile "$dir\empty.txt" 0
New-RandomFile "$dir\exact.bin" 1048576
New-RandomFile "$dir\plus1.bin" 1048577
Copy-Item "$dir\text.txt" "$dir\my file.txt"

foreach ($name in "text.txt", "random.bin", "empty.txt", "exact.bin", "plus1.bin", "my file.txt") {
    $src = "$dir\$name"
    & $exe c $src "$src.alifz" | Out-Null
    $c = $LASTEXITCODE -eq 0
    & $exe d "$src.alifz" "$src.out" | Out-Null
    $d = $LASTEXITCODE -eq 0
    fc.exe /b $src "$src.out" | Out-Null
    $same = $LASTEXITCODE -eq 0
    Check "round trip: $name" ($c -and $d -and $same)
    if ($c) { Write-Host "      $((Get-Item $src).Length) -> $((Get-Item "$src.alifz").Length) bytes" }
}

& $exe c "$dir\text.txt" "$dir\text.txt.alifz" 2>&1 | Out-Null
Check "refuses to overwrite" ($LASTEXITCODE -ne 0)

$bytes = [IO.File]::ReadAllBytes("$dir\random.bin.alifz")
$bytes[$bytes.Length - 1] = $bytes[$bytes.Length - 1] -bxor 255
[IO.File]::WriteAllBytes("$dir\bad.alifz", $bytes)
& $exe d "$dir\bad.alifz" "$dir\bad.out" 2>&1 | Out-Null
Check "detects corrupted file" (($LASTEXITCODE -ne 0) -and -not (Test-Path "$dir\bad.out"))

& $exe d "$dir\text.txt" "$dir\fake.out" 2>&1 | Out-Null
Check "rejects non-alifz file" ($LASTEXITCODE -ne 0)

Write-Host "Failed tests: $script:failed"