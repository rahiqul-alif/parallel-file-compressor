Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = Join-Path (Get-Location) "build\alifz.exe"
$dir = Join-Path (Get-Location) "test_data"
New-Item -ItemType Directory -Force $dir | Out-Null
$data = "$dir\bench.bin"
$out = "$dir\bench.alifz"

if (-not (Test-Path $data)) {
    Write-Host "Creating 256 MB test file..."
    $chunk = New-Object byte[] (4MB)
    (New-Object System.Random 1).NextBytes($chunk)
    for ($i = 0; $i -lt $chunk.Length; $i++) { $chunk[$i] = 97 + ($chunk[$i] -band 15) }
    $stream = [IO.File]::Create($data)
    foreach ($n in 1..64) { $stream.Write($chunk, 0, $chunk.Length) }
    $stream.Close()
}

function Measure-Run($t) {
    Remove-Item $out -Force -ErrorAction SilentlyContinue
    $text = & $exe c $data $out -t $t
    if ($LASTEXITCODE -ne 0) { Write-Host "Run failed"; exit 1 }
    $line = $text | Where-Object { $_ -like "Time*" }
    return [double]($line -replace '[^0-9.]', '')
}

Measure-Run 1 | Out-Null   # warm-up, not counted
$results = @()
foreach ($t in 1, 2, 4, 8, 12) {
    $avg = ((1..3 | ForEach-Object { Measure-Run $t }) | Measure-Object -Average).Average
    if ($t -eq 1) { $base = $avg }
    $results += [pscustomobject]@{
        Threads = $t
        Seconds = [math]::Round($avg, 3)
        MBps    = [math]::Round(256 / $avg, 1)
        Speedup = [math]::Round($base / $avg, 2)
    }
}
$results | Format-Table -AutoSize
$results | Export-Csv benchmarks\phase2_results.csv -NoTypeInformation