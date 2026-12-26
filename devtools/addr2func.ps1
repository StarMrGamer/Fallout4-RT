# Which game function holds an address: prints the source file with the nearest function address at or below each one.
# usage: devtools\addr2func.ps1 0x14295317d exe+0x27da34c ...
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$cache = Join-Path $env:TEMP 'f4_funcs.txt'
if (-not (Test-Path $cache)) {
    Get-ChildItem -Recurse -File -Filter *.cpp (Join-Path $root 'src') | ForEach-Object { if ($_.BaseName -match '_(14[0-9a-f]{7})$') { "$($Matches[1]) $($_.FullName.Substring($root.Length + 1))" } } | Sort-Object | Set-Content $cache
}
$rows = Get-Content $cache
$addrs = $rows | ForEach-Object { [Convert]::ToUInt64($_.Substring(0, 9), 16) }
foreach ($a in $args) {
    $s = "$a"; $v = if ($s -match '^exe\+0x([0-9a-f]+)$') { [Convert]::ToUInt64($Matches[1], 16) + 0x140000000 } else { [Convert]::ToUInt64(($s -replace '^0x', ''), 16) }
    $i = [Array]::BinarySearch($addrs, [UInt64]$v); if ($i -lt 0) { $i = (-bnot $i) - 1 }
    if ($i -ge 0) { '{0:x} -> {1} (+0x{2:x})' -f $v, $rows[$i], ($v - $addrs[$i]) } else { '{0:x} -> ?' -f $v }
}
