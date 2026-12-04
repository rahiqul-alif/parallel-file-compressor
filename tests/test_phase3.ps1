Set-Location (Split-Path $PSScriptRoot -Parent)
$exe = Join-Path (Get-Location) "build\alifz.exe"
$dir = Join-Path (Get-Location) "test_data\p3"
Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
$source = "$dir\My Folder"
New-Item -ItemType Directory -Force "$source\sub folder\deeper", "$source\emptydir", "$source\many", "$dir\nothing", "$dir\keep" | Out-Null
$script:failed = 0

function Check($name, $ok) {
    if ($ok) { Write-Host "PASS  $name" }
    else { Write-Host "FAIL  $name"; $script:failed++ }
}

function Run($mode, $from, $to, $t) {
    & $exe $mode $from $to -t $t 2>&1 | Out-Null
    return $LASTEXITCODE -eq 0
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

function Get-Crc($bytes) {
    [long]$c = 4294967295
    foreach ($b in $bytes) {
        $c = $c -bxor $b
        for ($i = 0; $i -lt 8; $i++) {
            if ($c -band 1) { $c = ($c -shr 1) -bxor 3988292384 }
            else { $c = $c -shr 1 }
        }
    }
    return $c -bxor 4294967295
}

# Builds a tiny archive by hand, holding one empty file with any name
function New-Archive($path, $name) {
    $t = New-Object IO.MemoryStream
    $w = New-Object IO.BinaryWriter($t)
    $w.Write([byte]0)
    $w.Write([uint16]$name.Length)
    $w.Write([uint64]0)
    $w.Write([byte[]][Text.Encoding]::Unicode.GetBytes($name))
    $w.Flush()
    $table = $t.ToArray()
    $m = New-Object IO.MemoryStream
    $w = New-Object IO.BinaryWriter($m)
    $w.Write([byte[]][Text.Encoding]::ASCII.GetBytes("ALFZ"))
    $w.Write([uint32]2)
    $w.Write([uint32]1048576)
    $w.Write([uint32]1)
    $w.Write([uint64]0)
    $w.Write([uint32]1)
    $w.Write([uint32]$table.Length)
    $w.Write([uint32](Get-Crc $table))
    $w.Write([byte[]]$table)
    $w.Flush()
    [IO.File]::WriteAllBytes($path, $m.ToArray())
}

$random = New-Object byte[] 3000000
(New-Object System.Random 3).NextBytes($random)
[IO.File]::WriteAllBytes("$source\big.bin", $random)
[IO.File]::WriteAllText("$source\readme.txt", ("folder compression test " * 50000))
[IO.File]::WriteAllText("$source\empty.txt", "")
[IO.File]::WriteAllText("$source\sub folder\deeper\note.txt", "deep file")
$special = "caf$([char]0x00E9) $([char]0x4E2D).txt"
[IO.File]::WriteAllText("$source\sub folder\$special", "non-English name")
foreach ($i in 1..200) { [IO.File]::WriteAllText("$source\many\file$i.txt", ("line $i " * $i)) }

$ok = (Run c $source "$dir\a1.alifz" 1) -and (Run c $source "$dir\a8.alifz" 8)
fc.exe /b "$dir\a1.alifz" "$dir\a8.alifz" | Out-Null
Check "folder: 1 and 8 threads give identical archive" ($ok -and ($LASTEXITCODE -eq 0))

$ok = Run d "$dir\a8.alifz" "$dir\restored" 8
Check "folder round trip (nested, empty, many, non-English)" ($ok -and ((Snapshot $source) -ceq (Snapshot "$dir\restored")))

$ok = (Run c "$dir\nothing" "$dir\nothing.alifz" 4) -and (Run d "$dir\nothing.alifz" "$dir\nothing2" 4)
Check "empty folder round trip" ($ok -and (Test-Path "$dir\nothing2"))

[IO.File]::WriteAllText("$dir\keep\mine.txt", "important")
$ok = Run d "$dir\a8.alifz" "$dir\keep" 8
Check "never restores into an existing folder" ((-not $ok) -and (Test-Path "$dir\keep\mine.txt"))

$bytes = [IO.File]::ReadAllBytes("$dir\a8.alifz")
$bytes[1500000] = $bytes[1500000] -bxor 255   # inside stored data of big.bin
[IO.File]::WriteAllBytes("$dir\bad.alifz", $bytes)
$ok = Run d "$dir\bad.alifz" "$dir\bad_out" 8
Check "corrupted data leaves nothing behind" ((-not $ok) -and -not (Test-Path "$dir\bad_out"))

$bytes = [IO.File]::ReadAllBytes("$dir\a8.alifz")
$bytes[45] = $bytes[45] -bxor 255
[IO.File]::WriteAllBytes("$dir\badtable.alifz", $bytes)
$ok = Run d "$dir\badtable.alifz" "$dir\badtable_out" 8
Check "detects corrupted file table" ((-not $ok) -and -not (Test-Path "$dir\badtable_out"))

New-Archive "$dir\good.alifz" "good.txt"
$ok = Run d "$dir\good.alifz" "$dir\good_out" 2
Check "hand-made safe archive opens" ($ok -and (Test-Path "$dir\good_out\good.txt"))

New-Archive "$dir\evil.alifz" "..\evil.txt"
$ok = Run d "$dir\evil.alifz" "$dir\evil_out" 2
Check "blocks writing outside the output folder" ((-not $ok) -and -not (Test-Path "$dir\evil.txt"))

New-Archive "$dir\device.alifz" "NUL"
Check "blocks reserved device names" (-not (Run d "$dir\device.alifz" "$dir\device_out" 2))

Write-Host "Failed tests: $script:failed"