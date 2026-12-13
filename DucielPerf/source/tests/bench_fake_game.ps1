# A stand-in for the game in tests/test_bench_campaign.py (tools/bench-campaign.ps1 -FakeGame).
# Reads Replays\bench.txt and ducielperf.cfg as ducielperf.dll does, and appends the rows a
# benchmark game would write to Replays\Results\bench_runs.csv (and lines to
# Logs\ducielperf.log). What goes wrong comes from fake_scenario.json in the game folder:
#   { "<tag>": { "fail": n, "kick": n, "partial": k, "setup": true, "old_dll": true } }
#   fail n     the first n games of that tag make no row (the game ends, as a crash would)
#   kick n     the first n games are logged out at each world entry (the 4 Dec night)
#   partial k  the first game makes only k rows
#   setup      the DLL refuses the window ("benchmark not started")
#   old_dll    an older DLL: no window_start_s value
# Every game is logged to fake_calls.log: "<tag>|<bench.txt line 2>|<netplay_runs>|<netplay_session>|<line 3>".
# A variant's frame time: 10 ms + 0.2 ms for each key it sets to 0 (whatever its place in the
# variants line), + "drift" ms (fake_scenario.json) per run of the game.
param([Parameter(Mandatory = $true)][string]$Game)
$ErrorActionPreference = 'Stop'
$enc = New-Object System.Text.UTF8Encoding($false)
$inv = [Globalization.CultureInfo]::InvariantCulture
$bench = [IO.File]::ReadAllLines((Join-Path $Game 'Replays\bench.txt'))
$cfg = @{}
foreach ($l in [IO.File]::ReadAllLines((Join-Path $Game 'ducielperf.cfg'))) { if ($l -match '^\s*(\w+)\s*=\s*(.*?)\s*$') { $cfg[$Matches[1]] = $Matches[2] } }
$rec = $bench[0]; $line2 = $bench[1]; $line3 = $bench[2]
$tag = if ($bench.Count -gt 3 -and $bench[3].StartsWith('tag=')) { $bench[3].Substring(4) } else { '' }
$base = $tag.Split('#')[0]
$runs = [int]$cfg['netplay_runs']; $session = [int]$cfg['netplay_session']
[IO.File]::AppendAllText((Join-Path $Game 'fake_calls.log'), "$base|$line2|$runs|$session|$line3`r`n", $enc)

$scen = @{}
$sp = Join-Path $Game 'fake_scenario.json'
if (Test-Path $sp) { $j = Get-Content -Raw $sp | ConvertFrom-Json; $p = $j.PSObject.Properties[$base]; if ($p) { $scen = $p.Value } }
$countPath = Join-Path $Game "fake_count_$($base -replace '[^\w\-\.]', '_').txt"
$call = 1 + $(if (Test-Path $countPath) { [int](Get-Content $countPath) } else { 0 })
Set-Content -Path $countPath -Value $call

$logDir = Join-Path $Game 'Logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$log = Join-Path $logDir 'ducielperf.log'
$t = { (Get-Date).ToString('HH:mm:ss.fff') }
$text = "$(& $t) ducielperf 1.0 loading`r`n"
function End-Game { [IO.File]::WriteAllText($log, $script:text, $enc); exit 0 }
if ($scen.setup) { $text += "$(& $t) netplay: benchmark not started: $($rec): the recording has fewer marked fights`r`n"; End-Game }
if ($scen.kick -and $call -le [int]$scen.kick) { $text += "$(& $t) netplay: autologin: back at the glue screens after 3 world entries; giving up in this process`r`n"; End-Game }
if ($scen.fail -and $call -le [int]$scen.fail) { $text += "$(& $t) (the game ends)`r`n"; End-Game }
if ($scen.partial -and $call -eq 1) { $runs = [Math]::Min($runs, [int]$scen.partial) }

# variants as the DLL reads them (parseVariants, variantForRun)
$variants = @()
if ($line3 -match '^\s*variants:(.*)$') { $variants = @($Matches[1].Split('|') | ForEach-Object { $_.Trim() }) }
function Get-VariantForRun([int]$left, [int]$k) {
    if ($k -le 1 -or $left -lt 0) { return 0 }
    $c = [Math]::Floor($left / $k); $p = $left % $k
    if ($c % 2) { return $k - 1 - $p } else { return $p }
}
$start = if ($line2 -match '^@([\d\.]+)[-+]') { [double]::Parse($Matches[1], $inv).ToString('0.0', $inv) } else { '100.0' }
if ($scen.old_dll) { $start = '' }
$csv = Join-Path $Game 'Replays\Results\bench_runs.csv'
$header = 'date,file,window_s,frames,avg_ms,sd_ms,p50_ms,p95_ms,p99_ms,max_ms,fed,packet_ms,world_render_ms,ui_onupdate_ms,' +
    'present_ms,ui_update_ms,variant,version,tag,run_in_proc,runs_left,variant_ok,main_cpu_ms,proc_cpu_ms,other_cpu_pct,' +
    'bg_frames,cursor_fixes,lua_hook,gc_ms,load_ms,window_start_s'
if (-not (Test-Path $csv)) { [IO.File]::WriteAllText($csv, $header + "`n", $enc) }
$rnd = New-Object Random ($call * 7919 + $base.Length)
for ($i = 1; $i -le $runs; $i++) {
    $left = $runs - $i
    $vi = 0; $variant = ''
    if ($variants.Count -ge 2) { $vi = Get-VariantForRun $left $variants.Count; $variant = $variants[$vi] }
    elseif ($tag.Contains('#')) { $variant = ''; $vi = if ($tag -match '=1') { 1 } else { 0 } }
    $zeros = if ($variant) { @($variant -split ' ' | Where-Object { $_ -match '=0$' }).Count } else { $vi }
    $avg = 10 + 0.2 * $zeros + 0.001 * $rnd.NextDouble() + $(if ($scen.drift) { [double]$scen.drift * $i } else { 0 })
    $date = (Get-Date).AddSeconds($i).ToString('yyyy-MM-dd HH:mm:ss')
    $row = @($date, $rec, '90.0', '9000', $avg.ToString('0.000', $inv), '1.0', '10', '14', '18', '40', '1000', '0.4', '6.0', '0.6',
        '0.2', '1.5', $variant, '1.0', $tag, "$i", "$left", '1', ($avg * 0.7).ToString('0.0000', $inv), ($avg * 0.9).ToString('0.0000', $inv),
        '0.50', '0', '0', '0', '0.1000', '2500', $start)
    [IO.File]::AppendAllText($csv, ($row -join ',') + "`n", $enc)
}
$text += "$(& $t) netplay: done`r`n"
End-Game
