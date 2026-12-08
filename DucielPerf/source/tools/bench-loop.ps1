# Replay benchmark loop (0.9.66, docs/measuring.md "Benchmark loop").
# For a night of experiments without anyone at the computer: tools\bench-campaign.ps1 (docs/bench-campaign.md).
#
# Each benchmark run is one game session: DucielPerf replays the recording after the world entry,
# writes the results and ends the game (netplay_exit=1), counting netplay_runs down; the last run
# sets netplay=0. This script relaunches the game after each run until netplay is 0. The login and
# character screens are passed by the DLL itself (netplay_autologin=1, set here): it does what
# Enter does there with what the login screen already holds (saved account, AutoLogin add-on).
#
#   tools\bench-loop.ps1 -Runs 6                       6 runs of the recording already chosen
#                                                      (Replays\bench.txt, DucielReplay's Benchmark)
#   tools\bench-loop.ps1 -Runs 6 -Set wr_m2=0           the same, with ducielperf.cfg changes first
#   tools\bench-loop.ps1                               the runs left in ducielperf.cfg
#   tools\bench-loop.ps1 -Runs 7 -OneSession -AB uimerge=0,1
#                                                      0.9.68: all 7 runs in one game session (netplay_session=1),
#                                                      uimerge switched live before each run: the warm-up and every
#                                                      other run with 0, the others with 1 (an odd -Runs gives
#                                                      3 + 3 measured runs); -AB none removes it
#
# Stops when netplay is 0, when a session ends without using a run (login failed, crash before the
# replay), or when a session takes longer than -TimeoutMin (the game is then left open).
param(
    [string]$Game = 'D:\OctoWoW',
    [int]$Runs = 0,
    [string]$Set = '',
    [int]$TimeoutMin = 15,
    [switch]$OneSession,   # 0.9.68: every run in one game session (warm runs: for A/B of live settings)
    [string]$AB = ''    # 0.9.68: key=a,b, a live setting alternated between runs (Replays\bench.txt, third line)
)
$ErrorActionPreference = 'Stop'
$cfg = Join-Path $Game 'ducielperf.cfg'
$enc = New-Object System.Text.UTF8Encoding($false)

function Get-Cfg([string]$key) {
    foreach ($l in [IO.File]::ReadAllLines($cfg)) {
        if ($l -match "^\s*$([regex]::Escape($key))\s*=\s*(.*?)\s*$") { return $Matches[1] }
    }
    return $null
}
function Set-Cfg([string]$key, $value) {
    $lines = [Collections.Generic.List[string]]([IO.File]::ReadAllLines($cfg))
    $done = $false
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match "^\s*$([regex]::Escape($key))\s*=") { $lines[$i] = "$key=$value"; $done = $true }
    }
    if (-not $done) { $lines.Add("$key=$value") }
    [IO.File]::WriteAllLines($cfg, $lines, $enc)
}
function Get-Wow { Get-Process -Name WoW -ErrorAction SilentlyContinue }

if (Get-Wow) { Write-Host 'The game is running: close it first.'; exit 1 }
foreach ($kv in ($Set -split '[,; ]+' | Where-Object { $_ })) {
    $k, $v = $kv -split '=', 2
    if ($null -eq $v -or -not $k) { Write-Host "-Set: '$kv' is not key=value"; exit 1 }
    Set-Cfg $k.Trim() $v.Trim(); Write-Host "ducielperf.cfg: $($k.Trim())=$($v.Trim())"
}
if ($Runs -gt 0) {
    if (-not (Test-Path (Join-Path $Game 'Replays\bench.txt'))) {
        Write-Host 'No Replays\bench.txt: choose the recording once with DucielReplay''s Benchmark button.'; exit 1
    }
    Set-Cfg 'netplay' 1; Set-Cfg 'netplay_runs' $Runs
}
if ($AB) {
    $bench = Join-Path $Game 'Replays\bench.txt'
    if (-not (Test-Path $bench)) { Write-Host 'No Replays\bench.txt: choose the recording once with DucielReplay''s Benchmark button.'; exit 1 }
    if ($AB -ne 'none' -and $AB -notmatch '^\s*[A-Za-z0-9_]+\s*=\s*-?\d+\s*,\s*-?\d+\s*$') { Write-Host "-AB: '$AB' is not key=a,b"; exit 1 }
    $lines = @([IO.File]::ReadAllLines($bench) | Select-Object -First 2)
    while ($lines.Count -lt 2) { $lines += '0' }
    if ($AB -ne 'none') { $lines += $AB.Trim() }
    [IO.File]::WriteAllLines($bench, [string[]]$lines, $enc)
    Write-Host ("Replays\bench.txt: " + ($(if ($AB -eq 'none') { 'no A/B setting' } else { "A/B $($AB.Trim())" })))
}
if ($OneSession) {
    Set-Cfg 'netplay_session' 1
    # every run in one session: the session timeout covers them all
    if (-not $PSBoundParameters.ContainsKey('TimeoutMin')) { $TimeoutMin = 15 * [Math]::Max(1, [int](Get-Cfg 'netplay_runs')) }
}
if ((Get-Cfg 'netplay') -eq '1' -and [int](Get-Cfg 'netplay_runs') -le 0) {
    Write-Host 'netplay=1 without a run count (netplay_runs=0): give -Runs N.'; exit 1
}
Set-Cfg 'netplay_autologin' 1
Set-Cfg 'netplay_exit' 1

$launcher = Join-Path $Game 'maximize-wow.ps1' # VanillaFixes.exe (DLL list), then the window maximized
$session = 0
while ((Get-Cfg 'netplay') -eq '1') {
    $left = [int](Get-Cfg 'netplay_runs')
    $session++
    Write-Host ("{0:HH:mm:ss} session {1}: {2} run(s) left, starting the game" -f (Get-Date), $session, $left)
    Start-Process powershell -WindowStyle Hidden -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$launcher`"") -WorkingDirectory $Game
    $t0 = Get-Date
    while (-not (Get-Wow)) {
        if (((Get-Date) - $t0).TotalSeconds -gt 90) { Write-Host 'The game did not start in 90 s; stopping.'; exit 1 }
        Start-Sleep -Milliseconds 500
    }
    while (Get-Wow) {
        if (((Get-Date) - $t0).TotalMinutes -gt $TimeoutMin) {
            Write-Host "The session is longer than $TimeoutMin min (stuck at login?); stopping, the game is left open."; exit 1
        }
        Start-Sleep -Seconds 2
    }
    $now = Get-Cfg 'netplay_runs'
    Write-Host ("{0:HH:mm:ss} session {1} ended after {2:N0} s" -f (Get-Date), $session, ((Get-Date) - $t0).TotalSeconds)
    if ((Get-Cfg 'netplay') -eq '1' -and [int]$now -ge $left) {
        Write-Host 'No run was used in that session (login failed or the game closed early): see Logs\ducielperf.log. Stopping.'; exit 1
    }
    Start-Sleep -Seconds 3 # let the process and its files go
}
Write-Host 'Benchmark done (netplay=0). Last runs:'
$csv = Join-Path $Game 'Replays\Results\bench_runs.csv'
if (Test-Path $csv) { Get-Content $csv -Tail ([Math]::Max([Math]::Max($session, $Runs), 1)) }
