param([string]$Times, [string]$Out)

$marks = @{}
foreach ($line in Get-Content $Times) {
    $id, $end, $what, $at = $line -split " "
    $marks["$id $what"] = [long]$at
    $marks["$id end"] = $end
}
$runs = foreach ($line in Get-Content "$Out.rows.txt") {
    $name, $id, $start, $exit, $cpu = $line -split " "
    if ($name -ne "host" -or -not $marks["$id end"]) { continue }
    $crash = $marks["$id crash"]
    $handled = $marks["$id handled"]
    [pscustomobject]@{
        End = $marks["$id end"]
        ToCrash = if ($crash) { ($crash - [long]$start) / 10000 } else { 0 }
        ToHandled = if ($crash -and $handled) { ($handled - $crash) / 10000 } else { -1 }
        ToGone = if ($handled) { ([long]$exit - $handled) / 10000 } elseif ($crash) { ([long]$exit - $crash) / 10000 } else { 0 }
        All = ([long]$exit - [long]$start) / 10000
        Start = [DateTime]::FromFileTimeUtc([long]$start).ToString("HH:mm:ss.fff")
    }
}
foreach ($group in $runs | Group-Object End) {
    $all = @($group.Group | Sort-Object All)
    $n = $all.Count
    $over = @($all | Where-Object { $_.All -gt 5000 }).Count
    "{0}: {1} programs, all: median {2:n0} ms, 99% {3:n0} ms, longest {4:n0} ms, over 5 s: {5}" -f $group.Name, $n, $all[[int]($n / 2)].All, $all[[int]($n * 0.99)].All, $all[-1].All, $over
    $all | Select-Object -Last 5 | ForEach-Object { "   {0} start to crash {1:n0}, crash to handled {2:n0}, handled to gone {3:n0} ms" -f $_.Start, $_.ToCrash, $_.ToHandled, $_.ToGone }
}
foreach ($group in Get-Content "$Out.rows.txt" | Where-Object { $_ -notmatch "^host " } | Group-Object { ($_ -split " ")[0] }) {
    $ms = @($group.Group | ForEach-Object { $f = $_ -split " "; ([long]$f[3] - [long]$f[2]) / 10000 } | Sort-Object)
    "{0}: {1} programs, median {2:n0} ms, longest {3:n0} ms" -f $group.Name, $ms.Count, $ms[[int]($ms.Count / 2)], $ms[-1]
}
if (Test-Path "$Out.slow.txt") { Get-Content "$Out.slow.txt" | Select-Object -First 700 }
