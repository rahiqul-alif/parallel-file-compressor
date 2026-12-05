Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = "$PWD\build\alifz.exe"
$tmp = "$PWD\test_data\real_tmp"
New-Item -ItemType Directory -Force $tmp | Out-Null

function Run($mode, $from, $to, $t) {
    Remove-Item -LiteralPath $to -Force -ErrorAction SilentlyContinue
    $text = & $exe $mode $from $to -t $t
    if ($LASTEXITCODE -ne 0) { Write-Host "Run failed: $from"; exit 1 }
    $line = $text | Where-Object { $_ -like "Time*" }
    return [double]($line -replace '[^0-9.]', '')
}

$results = foreach ($f in Get-ChildItem test_data\real -File | Where-Object Length -gt 0) {
    Run c $f.FullName "$tmp\x.alifz" 12 | Out-Null      # warm-up
    foreach ($t in 1, 4, 12) {
        $c = ((1..3 | ForEach-Object { Run c $f.FullName "$tmp\x.alifz" $t }) | Measure-Object -Average).Average
        $d = ((1..3 | ForEach-Object { Run d "$tmp\x.alifz" "$tmp\x.out" $t }) | Measure-Object -Average).Average
        $same = (Get-FileHash -LiteralPath $f.FullName).Hash -eq (Get-FileHash "$tmp\x.out").Hash
        [pscustomobject]@{
            File     = $f.Name
            MB       = [math]::Round($f.Length / 1MB, 1)
            Saved    = [math]::Round(100 * (1 - (Get-Item "$tmp\x.alifz").Length / $f.Length), 1)
            Threads  = $t
            CompSec  = [math]::Round($c, 3)
            DecSec   = [math]::Round($d, 3)
            Verified = $same
        }
    }
}
Remove-Item $tmp -Recurse -Force
$results | Format-Table -AutoSize
$results | Export-Csv benchmarks\real_results.csv -NoTypeInformation