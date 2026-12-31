param([string]$Times, [string]$Out, [string]$Stop, [double]$SlowSeconds = 2.5)

$cdb = "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
$symbols = "srv*C:\symbols*https://msdl.microsoft.com/download/symbols"
$names = "host", "WerFault", "WerFaultSecure", "wermgr"
$seen = @{}
$started = @{}
$shown = @{}
$snapshots = 0
$rows = [System.Collections.Generic.List[string]]::new()

function Stacks([int]$id) {
    & $cdb -pv -p $id -y $symbols -c ".lines; ~*kn 40; !locks; q" 2>&1 | Where-Object { $_ -notmatch "^(ModLoad|\s*$)" } | Select-Object -First 90
}

while (-not (Test-Path $Stop)) {
    foreach ($p in Get-Process -Name $names -ErrorAction SilentlyContinue) {
        if ($seen.ContainsKey($p.Id)) { continue }
        try {
            $null = $p.Handle
            $started[$p.Id] = $p.StartTime
            if ($started[$p.Id]) { $seen[$p.Id] = $p }
        } catch { }
    }
    foreach ($id in @($seen.Keys)) {
        $p = $seen[$id]
        if ($p.HasExited) {
            $gone = if ($p.ExitTime) { $p.ExitTime } else { Get-Date }
            $rows.Add("$($p.ProcessName) $id $($started[$id].ToFileTimeUtc()) $($gone.ToFileTimeUtc()) 0")
            $seen.Remove($id)
            $shown.Remove($id)
            continue
        }
        $age = ((Get-Date) - $started[$id]).TotalSeconds
        if ($p.ProcessName -eq "host" -and $age -gt $SlowSeconds -and -not $shown.ContainsKey($id) -and $snapshots -lt 6) {
            $shown[$id] = $true
            $snapshots++
            $text = @("=== host $id is $([math]::Round($age, 1)) s old at $((Get-Date).ToFileTimeUtc())")
            $text += Get-Content $Times | Where-Object { $_ -match "^$id " }
            $text += Get-CimInstance Win32_Process |
                Where-Object { $_.Name -match "^(host|wer|recomp|conhost|cdb|MsMpEng|svchost)" -and ($_.Name -ne "svchost.exe" -or $_.CommandLine -match "WerSvc|WerSvcGroup") } |
                ForEach-Object { "process $($_.ProcessId) parent $($_.ParentProcessId) $($_.Name) started $($_.CreationDate.ToString('HH:mm:ss.fff')) cpu $(($_.KernelModeTime + $_.UserModeTime) / 10000) ms: $($_.CommandLine)" }
            $text += "--- stacks of host $id"
            $text += Stacks $id
            foreach ($w in Get-Process -Name "WerFault" -ErrorAction SilentlyContinue) {
                $text += "--- stacks of WerFault $($w.Id)"
                $text += Stacks $w.Id
            }
            $text | Out-File -Append -Encoding utf8 "$Out.slow.txt"
        }
    }
    Start-Sleep -Milliseconds 60
}
$rows | Out-File -Encoding utf8 "$Out.rows.txt"
