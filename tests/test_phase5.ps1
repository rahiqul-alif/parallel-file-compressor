Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = Join-Path (Get-Location) "build\alifz.exe"
$dir = Join-Path (Get-Location) "test_data\p5"
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
$src = "$dir\Pack"
New-Item -ItemType Directory -Force "$src\sub\deeper", "$src\emptydir", "$src\many" | Out-Null
$script:failed = 0

function Check($name, $ok) {
    if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:failed++ }
}
function Run($mode, $from, $to, $t) {
    & $exe $mode $from $to -t $t 2>&1 | Out-Null
    return $LASTEXITCODE -eq 0
}
function X($archive, $out, $t, $paths) {
    & $exe x $archive $out -t $t @paths 2>&1 | Out-Null
    return $LASTEXITCODE -eq 0
}
function Same($a, $b) {
    return (Test-Path -LiteralPath $b) -and ((Get-FileHash -LiteralPath $a).Hash -eq (Get-FileHash -LiteralPath $b).Hash)
}
function Snapshot($root) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $lines = foreach ($item in [IO.Directory]::GetFileSystemEntries($root, "*", [IO.SearchOption]::AllDirectories)) {
        $rel = $item.Substring($root.Length)
        if ([IO.Directory]::Exists($item)) { "D $rel" }
        else { "F $rel " + [Convert]::ToBase64String($sha.ComputeHash([IO.File]::ReadAllBytes($item))) }
    }
    return (($lines | Sort-Object) -join "`n")
}

$random = New-Object byte[] 3000000
(New-Object System.Random 3).NextBytes($random)
[IO.File]::WriteAllBytes("$src\big.bin", $random)
[IO.File]::WriteAllText("$src\readme.txt", ("folder compression test " * 50000))
[IO.File]::WriteAllText("$src\empty.txt", "")
[IO.File]::WriteAllText("$src\sub\deeper\note.txt", "deep file")
$special = "caf$([char]0x00E9) $([char]0x4E2D).txt"
[IO.File]::WriteAllText("$src\sub\$special", "non-English name")
foreach ($i in 1..200) { [IO.File]::WriteAllText("$src\many\file$i.txt", ("line $i " * $i)) }

$archive = "$dir\pack.alifz"
Check "test archive is made" (Run c $src $archive 8)

$lines = @(& $exe l $archive)
Check "lists every entry" (($lines.Count -eq 209) -and ($lines -contains "F`t3000000`tbig.bin"))

$ok = X $archive "$dir\o1" 4 @("big.bin")
Check "extracts one file, nothing else" ($ok -and (Same "$src\big.bin" "$dir\o1\big.bin") -and (@(Get-ChildItem "$dir\o1" -Recurse).Count -eq 1))

$ok = X $archive "$dir\o2" 4 @("readme.txt")
Check "extracts a file that crosses a block boundary" ($ok -and (Same "$src\readme.txt" "$dir\o2\readme.txt"))

$ok = X $archive "$dir\o3" 2 @("sub")
Check "extracts a folder with everything inside" ($ok -and ((Snapshot "$src\sub") -ceq (Snapshot "$dir\o3\sub")))

$ok = X $archive "$dir\o4" 4 @("sub\$special")
Check "extracts a non-English file name" ($ok -and (Same "$src\sub\$special" "$dir\o4\sub\$special"))

$pick = @("big.bin", "many", "readme.txt")
$ok = (X $archive "$dir\t1" 1 $pick) -and (X $archive "$dir\t8" 8 $pick)
Check "1 and 8 threads give identical output" ($ok -and ((Snapshot "$dir\t1") -ceq (Snapshot "$dir\t8")) -and (Same "$src\big.bin" "$dir\t8\big.bin"))

$ok = X $archive "$dir\all" 8 @("big.bin", "emptydir", "empty.txt", "many", "readme.txt", "sub")
Check "choosing everything restores the whole tree" ($ok -and ((Snapshot $src) -ceq (Snapshot "$dir\all")))

New-Item -ItemType Directory "$dir\keep" | Out-Null
[IO.File]::WriteAllText("$dir\keep\mine.txt", "important")
$ok = X $archive "$dir\keep" 4 @("big.bin")
Check "never extracts into an existing folder" ((-not $ok) -and (Test-Path "$dir\keep\mine.txt") -and -not (Test-Path "$dir\keep\big.bin"))

$ok = X $archive "$dir\o9" 4 @("nothing.txt")
Check "rejects a path that is not in the archive" ((-not $ok) -and -not (Test-Path "$dir\o9"))

Check "rejects 0 threads" (-not (X $archive "$dir\o0" 0 @("big.bin")))

$bytes = [IO.File]::ReadAllBytes($archive)
$bytes[1500000] = $bytes[1500000] -bxor 255      # inside the stored data of big.bin
[IO.File]::WriteAllBytes("$dir\bad.alifz", $bytes)
$ok = X "$dir\bad.alifz" "$dir\d1" 4 @("readme.txt")
Check "ignores damage in blocks it does not need" ($ok -and (Same "$src\readme.txt" "$dir\d1\readme.txt"))
$ok = X "$dir\bad.alifz" "$dir\d2" 4 @("big.bin")
Check "detects damage in a needed block and cleans up" ((-not $ok) -and -not (Test-Path "$dir\d2"))

[IO.File]::WriteAllBytes("$dir\short.alifz", [byte[]]$bytes[0..1500000])
$ok = X "$dir\short.alifz" "$dir\s1" 4 @("big.bin")
Check "detects a cut-off archive and cleans up" ((-not $ok) -and -not (Test-Path "$dir\s1"))

Write-Host "Failed tests: $script:failed"