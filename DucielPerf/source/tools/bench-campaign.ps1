# Unattended benchmark campaign (docs/bench-campaign.md; several recordings, 1.0).
#
# Runs a list of experiments from a JSON file for hours without anyone at the computer,
# and keeps going when something fails:
#   - the campaign is a list of segments: a recording and a part of it (a marked fight,
#     or a time window "start" .. "end" on DucielReplay's clock), each with its own
#     experiments (variants, runs, games) and settings; a campaign file in the first form (one
#     "recording" and its "experiments") is one segment;
#   - the games go through the segments in rounds, forward then backward (A B C, C B A:
#     a drift through the night is spread over every segment), one game of each
#     experiment a round ("order": "sequential": each experiment to its end, in the
#     file's order);
#   - progress is the rows the DLL appends to Replays\Results\bench_runs.csv (its tag
#     column names the segment and the experiment, "<segment>.<experiment>"): a game cut
#     short leaves its rows, the next game of that experiment makes the rest;
#   - a game that makes no progress (login refused, server down, crash, stuck dialog) is
#     killed after -StallMin minutes without a new row; one whose ducielperf.log says it
#     cannot go on (logged out to the character screen 3 times, the benchmark could not
#     start) is killed at once. The next experiment goes on; after 2 failed games in a
#     row the campaign waits (2, 5, 10, 20, then 30 min). A game logged out at each world
#     entry (server side, 4 Dec) pauses the whole campaign instead ("kick_pause_min",
#     30, 60, 60 min), then the same experiment again: a failure of its own only when the
#     kicks go on after the last pause. An experiment is skipped after
#     -MaxFailures failed games of its own in a row, a segment whose window the DLL
#     refuses (no such fight, window past the end) at the first refusal;
#   - a state file (Replays\Results\campaign_<name>\state.json) keeps what is done:
#     started again, the campaign carries on with what is left (-Restart: from zero);
#   - ducielperf.cfg and Replays\bench.txt are backed up at the start and put back at the end;
#   - the display and the computer are kept awake while it runs;
#   - it stops launching games after -Hours;
#   - the rows that count are the ones made since the campaign's first start (state.json
#     "_since"): a segment and experiment named as in an earlier night start from zero;
#   - "addons": the bench character's addon profile (enabled addons, their .toc Version and
#     a hash of their code) is checked against a reference before the night and before each
#     game; a mismatch stops the campaign ("on_mismatch": "refuse") or is logged ("warn").
#     Each game's profile fingerprint goes to campaign_<name>\games.csv and the report.
#
#   tools\bench-campaign.ps1 -Campaign tools\campaign-night.json -DryRun     the plan and its duration
#   tools\bench-campaign.ps1 -Campaign tools\campaign-night.json -Hours 8
#   tools\bench-campaign.ps1 -Campaign <file> -SaveAddonProfile <profile.json> [-AddonsTxt <AddOns.txt>]
#
# Experiments:
#   mode "session": every run in one game (netplay_session=1); "variants" switched live
#     before each run in balanced order (the DLL's bench.txt "variants:" line). The first
#     runs of each game are the warm-up (left out): "warmup_s" seconds of runs (made into a
#     number of runs from the segment's run spacing in earlier rows, else run_s) or
#     "warmup_runs"; 1 run by default. "sessions" games of "runs" measured runs each; the
#     variants' order differs from game to game ("game_order": "rotate", the default, a
#     Latin square over the games; "reverse"; "shuffle", seeded; "same").
#     One variant only ("variants": ["base"]): a reference measurement, no comparison.
#   mode "login": one run per game (cold); the runner sets each run's variant in
#     ducielperf.cfg before starting the game (for settings that only apply at startup,
#     and for load times). "runs" measured runs, plus one warm-up run first.
param(
    [Parameter(Mandatory = $true)][string]$Campaign,
    [string]$Game = '',
    [double]$Hours = 8,
    [int]$MaxFailures = 5,
    [double]$StallMin = 0,   # 0: from the campaign (stall_min), else 8; at least 2 runs' time plus 2 min
    [switch]$DryRun,
    [switch]$Restart,
    [string]$Only = '',      # comma-separated segment, experiment or <segment>.<experiment> names: only these
    [string]$SaveAddonProfile = '', # writes the bench character's addon profile to this JSON (a reference for "addons") and exits
    [string]$AddonsTxt = '',  # with -SaveAddonProfile: which addons are enabled from this AddOns.txt (e.g. a snapshot), not the character's
    [string]$FakeGame = ''   # tests only (tests/test_bench_campaign.py): this script plays the game; no game is started or killed
)
$ErrorActionPreference = 'Stop'
$enc = New-Object System.Text.UTF8Encoding($false)
$camp = Get-Content -Raw -Path $Campaign | ConvertFrom-Json
if (-not $Game) { $Game = if ($camp.game) { $camp.game } else { 'D:\OctoWoW' } }
$cfgPath = Join-Path $Game 'ducielperf.cfg'
$benchTxt = Join-Path $Game 'Replays\bench.txt'
$results = Join-Path $Game 'Replays\Results'
$csvPath = Join-Path $results 'bench_runs.csv'
$gameLog = Join-Path $Game 'Logs\ducielperf.log'
$name = if ($camp.name) { $camp.name } else { [IO.Path]::GetFileNameWithoutExtension($Campaign) }
$dir = Join-Path $results "campaign_$name"
$statePath = Join-Path $dir 'state.json'
$logPath = Join-Path $dir 'campaign.log'
if ($StallMin -le 0) { $StallMin = if ($camp.stall_min) { [double]$camp.stall_min } else { 8 } }
$deadline = (Get-Date).AddHours($Hours)
$cfgBackup = Join-Path $dir 'ducielperf.cfg.before'
$benchBackup = Join-Path $dir 'bench.txt.before'
New-Item -ItemType Directory -Force -Path $dir | Out-Null

function Log([string]$msg) {
    $line = '{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $msg
    Write-Host $line
    [IO.File]::AppendAllText($logPath, $line + "`r`n", $enc)
}

# --- the campaign file -----------------------------------------------------------------------
# "550", 550, "9:10", "1:02:03" -> seconds
function ConvertTo-Seconds($v, [string]$what) {
    if ($null -eq $v -or "$v" -eq '') { return $null }
    $s = "$v".Trim()
    if ($s -match '^\d+(\.\d+)?$') { return [double]::Parse($s, [Globalization.CultureInfo]::InvariantCulture) }
    if ($s -match '^(?:(\d+):)?(\d+):(\d+(?:\.\d+)?)$') {
        $h = if ($Matches[1]) { [double]$Matches[1] } else { 0 }
        return $h * 3600 + [double]$Matches[2] * 60 + [double]::Parse($Matches[3], [Globalization.CultureInfo]::InvariantCulture)
    }
    throw "$($what): '$s' is not a time (seconds, m:ss or h:mm:ss)"
}
function Format-Seconds([double]$s) {
    $t = [TimeSpan]::FromSeconds($s)
    if ($t.TotalHours -ge 1) { return '{0}:{1:mm\:ss}' -f [int][Math]::Floor($t.TotalHours), $t }
    return '{0}:{1:ss}' -f [int][Math]::Floor($t.TotalMinutes), $t
}
function Get-Prop($obj, [string]$key) {
    if ($null -eq $obj) { return $null }
    $p = $obj.PSObject.Properties[$key]
    if ($p) { return $p.Value } else { return $null }
}
$inv = [Globalization.CultureInfo]::InvariantCulture

# --- the addon profile -------------------------------------------------------------------------
# The addons the bench character loads: the folders of Interface\AddOns with a <name>.toc (not
# Blizzard_*), less the ones its AddOns.txt says are disabled (not listed: enabled). Each with
# its .toc "## Version" and a hash of its code (.toc, .lua, .xml: paths and contents; 3000 files,
# 290 MB in 2 s). The fingerprint: 10 hex digits over the names, versions and hashes.
$addonsCfg = Get-Prop $camp 'addons'
$addonChar = "$(Get-Prop $addonsCfg 'character')"
$addonMode = if ("$(Get-Prop $addonsCfg 'on_mismatch')" -eq 'warn') { 'warn' } else { 'refuse' }
function Get-AddonStates([string]$txt) {
    $h = @{}
    foreach ($l in [IO.File]::ReadAllLines($txt)) {
        if ($l -match '^\s*([^:]+?)\s*:\s*(enabled|disabled)\s*$') { $h[$Matches[1].Trim([char]0xFEFF).ToLowerInvariant()] = ($Matches[2] -eq 'enabled') }
    }
    return $h
}
function Get-Fingerprint($list) {
    $s = (@($list.Keys | ForEach-Object { "$($_.ToLowerInvariant())|$($list[$_].version)|$($list[$_].hash)" }) -join "`n")
    $sha = [Security.Cryptography.SHA1]::Create()
    return ([BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($s))) -replace '-', '').Substring(0, 10).ToLowerInvariant()
}
function Get-AddonProfile([string]$txt) {
    if (-not $txt) { $txt = Join-Path $Game "WTF\Account\$($addonChar -replace '/', '\')\AddOns.txt" }
    if (-not (Test-Path -LiteralPath $txt)) { throw ("addon profile: no $txt" + ' ("addons": "character" is <account>/<realm>/<character>)') }
    $states = Get-AddonStates $txt
    $list = [ordered]@{}
    $root = Join-Path $Game 'Interface\AddOns'
    $dirs = if (Test-Path -LiteralPath $root) { @(Get-ChildItem -LiteralPath $root -Directory | Sort-Object { $_.Name.ToLowerInvariant() }) } else { @() }
    foreach ($d in $dirs) {
        if ($d.Name -like 'Blizzard_*') { continue }
        $toc = Join-Path $d.FullName "$($d.Name).toc"
        if (-not (Test-Path -LiteralPath $toc)) { continue }
        $key = $d.Name.ToLowerInvariant()
        if ($states.ContainsKey($key) -and -not $states[$key]) { continue }
        $ver = ''
        foreach ($l in [IO.File]::ReadAllLines($toc)) { if ($l -match '^\s*##\s*Version\s*:\s*(.*?)\s*$') { $ver = $Matches[1]; break } }
        $h = [Security.Cryptography.SHA1]::Create()
        $files = @(Get-ChildItem -LiteralPath $d.FullName -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Extension -in @('.lua', '.xml', '.toc') } | Sort-Object { $_.FullName.ToLowerInvariant() })
        foreach ($f in $files) {
            $rel = [Text.Encoding]::UTF8.GetBytes($f.FullName.Substring($d.FullName.Length).ToLowerInvariant() + "`n")
            [void]$h.TransformBlock($rel, 0, $rel.Length, $null, 0)
            $b = [IO.File]::ReadAllBytes($f.FullName)
            [void]$h.TransformBlock($b, 0, $b.Length, $null, 0)
        }
        [void]$h.TransformFinalBlock([byte[]]@(), 0, 0)
        $list[$d.Name] = [ordered]@{ version = $ver; hash = ([BitConverter]::ToString($h.Hash) -replace '-', '').Substring(0, 12).ToLowerInvariant() }
    }
    return [pscustomobject]@{ character = $addonChar; addons_txt = $txt; fingerprint = (Get-Fingerprint $list); addons = $list }
}
# The reference: a profile written by -SaveAddonProfile (names, versions, hashes compared), or an
# AddOns.txt (which addons are enabled only). Returns @(profile, names only).
function Read-AddonReference([string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { throw "addon profile: the reference $path does not exist (make it with -SaveAddonProfile)" }
    if ($path -match '\.txt$') { return @((Get-AddonProfile $path), $true) }
    $j = Get-Content -Raw -LiteralPath $path | ConvertFrom-Json
    $list = [ordered]@{}
    foreach ($q in $j.addons.PSObject.Properties) { $list[$q.Name] = [ordered]@{ version = "$($q.Value.version)"; hash = "$($q.Value.hash)" } }
    return @([pscustomobject]@{ character = "$($j.character)"; fingerprint = "$($j.fingerprint)"; addons = $list }, $false)
}
function Compare-AddonProfile($ref, $cur, [bool]$namesOnly) {
    $diff = @()
    $rk = @($ref.addons.Keys); $ck = @($cur.addons.Keys)
    foreach ($n in $rk) { if ($ck -notcontains $n) { $diff += "$($n): loaded in the reference, not now (disabled or removed)" } }
    foreach ($n in $ck) { if ($rk -notcontains $n) { $diff += "$($n): loaded now, not in the reference" } }
    if (-not $namesOnly) {
        foreach ($n in $rk) {
            if ($ck -notcontains $n) { continue }
            $a = $ref.addons[$n]; $b = $cur.addons[$n]
            if ("$($a.version)" -ne "$($b.version)") { $diff += "$($n): version $($a.version) -> $($b.version)" }
            elseif ("$($a.hash)" -ne "$($b.hash)") { $diff += "$($n): code changed (version $($b.version) both)" }
        }
    }
    return , $diff
}
if ($SaveAddonProfile) {
    if (-not $addonChar) { throw "-SaveAddonProfile: the campaign file has no `"addons`": { `"character`": `"<account>/<realm>/<character>`" }" }
    $p = Get-AddonProfile $AddonsTxt
    $o = [ordered]@{ character = $addonChar; addons_txt = $p.addons_txt; saved = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss')
        fingerprint = $p.fingerprint; addons = $p.addons }
    [IO.File]::WriteAllText($SaveAddonProfile, ($o | ConvertTo-Json -Depth 5), $enc)
    Write-Host "addon profile $($p.fingerprint): $($p.addons.Count) addon(s) loaded by $addonChar (enabled as in $($p.addons_txt)) -> $SaveAddonProfile"
    exit 0
}

# The segments:"segments", or the first form (one recording, its experiments) as
# one segment without a name (its tags stay the experiment names).
$segs = @()
$seq = 0
$rawSegs = if ($null -ne (Get-Prop $camp 'segments')) { @($camp.segments) } else { @($camp) }
$multi = $null -ne (Get-Prop $camp 'segments')
foreach ($rs in $rawSegs) {
    $sn = if ($multi) { "$(Get-Prop $rs 'name')" } else { '' }
    if ($multi -and $sn -notmatch '^[\w\-]+$') { throw "segment name '$sn': letters, digits, _ - only (no dot: the tag is <segment>.<experiment>)" }
    $rec = Get-Prop $rs 'recording'
    if (-not $rec) { $rec = Get-Prop $camp 'recording' }
    if (-not $rec) { throw "segment '$sn': no recording" }
    $fight = Get-Prop $rs 'fight'
    $start = ConvertTo-Seconds (Get-Prop $rs 'start') "segment '$sn' start"
    $end = ConvertTo-Seconds (Get-Prop $rs 'end') "segment '$sn' end"
    $len = ConvertTo-Seconds (Get-Prop $rs 'length') "segment '$sn' length"
    if ($null -ne $start) {
        if ($null -ne $fight) { throw "segment '$sn': a fight or a time window (start / end), not both" }
        if ($null -eq $end -and $null -ne $len) { $end = $start + $len }
        if ($null -eq $end -or $end -le $start) { throw "segment '$sn': start needs an end (or a length) after it" }
        $line2 = '@' + $start.ToString('0.###', $inv) + '-' + $end.ToString('0.###', $inv)
        $where = "$(Format-Seconds $start)-$(Format-Seconds $end) ($([int]($end - $start)) s)"
    } else {
        if ($null -ne $end -or $null -ne $len) { throw "segment '$sn': end / length without a start" }
        $f = if ($null -ne $fight) { [int]$fight } else { 1 }
        if ($f -lt 1) { throw "segment '$sn': fight counts from 1" }
        $line2 = "$($f - 1)"
        $where = "fight $f"
    }
    $runS = Get-Prop $rs 'run_s'; if (-not $runS) { $runS = Get-Prop $camp 'run_s' }; if (-not $runS) { $runS = 130 }
    $loginS = Get-Prop $rs 'login_run_s'; if (-not $loginS) { $loginS = Get-Prop $camp 'login_run_s' }; if (-not $loginS) { $loginS = 160 }
    $seg = [pscustomobject]@{
        name = $sn; recording = "$rec"; line2 = $line2; where = $where; timed = ($null -ne $start)
        start = $start; run_s = [double]$runS; login_run_s = [double]$loginS
        cfg = $(if ($multi) { Get-Prop $rs 'cfg' } else { $null }); note = "$(Get-Prop $rs 'note')"
        raw = $(if ($multi) { $rs } else { $null }); reference = [bool](Get-Prop $rs 'reference')
        exps = @()
    }
    foreach ($e in @(Get-Prop $rs 'experiments')) {
        if ($null -eq $e) { continue }
        if ($e.name -notmatch '^[\w\-\.]+$') { throw "experiment name '$($e.name)': letters, digits, _ - . only" }
        if (@($e.variants).Count -lt 1) { throw "experiment $($e.name): no variant" }
        $tag = if ($sn) { "$sn.$($e.name)" } else { "$($e.name)" }
        $seg.exps += [pscustomobject]@{ tag = $tag; seg = $seg; e = $e; mode = $(if ($e.mode -eq 'login') { 'login' } else { 'session' })
            runs = [int]$e.runs; sessions = $(if ($e.sessions) { [int]$e.sessions } else { 1 }); fails = 0; order = $seq++
            warmup = 1; warmup_s = $null; period = [double]$runS; game_order = 'rotate' }
    }
    if (-not $seg.exps.Count) { throw "segment '$sn': no experiment" }
    $segs += $seg
}
$jobs = @($segs | ForEach-Object { $_.exps })
$dup = @($jobs | Group-Object tag | Where-Object { $_.Count -gt 1 } | ForEach-Object { $_.Name })
if ($dup.Count) { throw "experiment named twice in a segment: $($dup -join ', ')" }
if ($Only) {
    $pick = $Only -split '\s*,\s*'
    $jobs = @($jobs | Where-Object { $pick -contains $_.tag -or $pick -contains $_.e.name -or $pick -contains $_.seg.name })
    if (-not $jobs.Count) { throw "-Only $($Only): no such segment or experiment" }
}
$order = if ("$(Get-Prop $camp 'order')" -eq 'sequential') { 'sequential' } else { 'interleave' }

# --- ducielperf.cfg ------------------------------------------------------------------------
function Set-CfgValues($lines, $values) {
    foreach ($k in $values.Keys) {
        $done = $false
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match "^\s*$([regex]::Escape($k))\s*=") { $lines[$i] = "$k=$($values[$k])"; $done = $true }
        }
        if (-not $done) { $lines.Add("$k=$($values[$k])") }
    }
}
function ConvertTo-Hash($obj) {
    $h = [ordered]@{}
    if ($null -ne $obj) { foreach ($p in $obj.PSObject.Properties) { $h[$p.Name] = $p.Value } }
    return $h
}
# "k=v k2=w" / "base" -> ordered hash
function ConvertFrom-Variant([string]$v) {
    $h = [ordered]@{}
    foreach ($kv in ($v -split '[\s,;]+' | Where-Object { $_ -and $_ -ne 'base' })) {
        $k, $val = $kv -split '=', 2
        if ($null -eq $val -or -not $k) { throw "variant '$v': '$kv' is not key=value" }
        $h[$k.Trim()] = $val.Trim()
    }
    return $h
}
# Writes ducielperf.cfg = the backup + the campaign's cfg + the segment's + the experiment's + $extra.
function Write-SessionCfg($job, $extra) {
    $lines = [Collections.Generic.List[string]]([IO.File]::ReadAllLines($cfgBackup))
    Set-CfgValues $lines (ConvertTo-Hash $camp.cfg)
    Set-CfgValues $lines (ConvertTo-Hash $job.seg.cfg)
    Set-CfgValues $lines (ConvertTo-Hash $job.e.cfg)
    Set-CfgValues $lines $extra
    [IO.File]::WriteAllLines($cfgPath, $lines, $enc)
}
# The values a game of $job starts with before any variant: the cfg (its backup once the
# campaign runs) + the campaign's cfg + the segment's + the experiment's.
function Get-EffectiveCfg($job) {
    $src = if ((Test-Path $cfgBackup) -and -not $Restart) { $cfgBackup } else { $cfgPath }
    $h = @{}
    foreach ($l in [IO.File]::ReadAllLines($src)) { if ($l -match '^\s*([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$') { $h[$Matches[1]] = $Matches[2] } }
    foreach ($p in @($camp.cfg, $job.seg.cfg, $job.e.cfg)) { if ($null -ne $p) { foreach ($q in $p.PSObject.Properties) { $h[$q.Name] = "$($q.Value)" } } }
    return $h
}
# Every variant with a value for every key any variant of $job sets ("base" gets the start values),
# so the comparison does not depend on what the game was started with.
function Get-ExplicitVariants($job) {
    $eff = Get-EffectiveCfg $job
    $parsed = @(@($job.e.variants) | ForEach-Object { ConvertFrom-Variant $_ })
    $keys = @()
    foreach ($vh in $parsed) { foreach ($kk in $vh.Keys) { if ($keys -notcontains $kk) { $keys += $kk } } }
    if ($keys.Count -gt 16) { throw "experiment $($job.tag): $($keys.Count) keys, the DLL takes 16 a variant" }
    if ($parsed.Count -gt 16) { throw "experiment $($job.tag): $($parsed.Count) variants, the DLL takes 16" }
    $out = @()
    foreach ($vh in $parsed) {
        $full = [ordered]@{}
        foreach ($kk in $keys) {
            if ($vh.Contains($kk)) { $full[$kk] = "$($vh[$kk])" }
            elseif ($eff.ContainsKey($kk)) { $full[$kk] = $eff[$kk] }
            else { throw "experiment $($job.tag): '$kk' has no value in ducielperf.cfg or the campaign's cfg (give one: its default)" }
        }
        $out += , $full
    }
    return , $out
}
function Format-Variant($full) { return (($full.Keys | ForEach-Object { "$_=$($full[$_])" }) -join ' ') }
function Write-BenchTxt($seg, [string]$variantLine, [string]$tag) {
    [IO.File]::WriteAllLines($benchTxt, [string[]]@($seg.recording, $seg.line2, $variantLine, "tag=$tag"), $enc)
}
function Restore-Files {
    if (Test-Path $cfgBackup) { Copy-Item -Force $cfgBackup $cfgPath }
    if (Test-Path $benchBackup) { Copy-Item -Force $benchBackup $benchTxt }
}

# --- results ---------------------------------------------------------------------------------
# All rows of bench_runs.csv, read once per check (the DLL may be appending or rewriting the
# header right now: a failed read is tried again). An array (empty: no row yet), $null: not read.
# (Arrays are returned whole, with the unary comma: PowerShell would unroll them, an empty one
# into $null and one row into the row.)
function Read-AllRows {
    if (-not (Test-Path $csvPath)) { return , @() }
    $rows = $null
    for ($i = 0; $i -lt 10 -and $null -eq $rows; $i++) {
        try { $rows = @(Import-Csv -Path $csvPath -ErrorAction Stop) } catch { Start-Sleep -Milliseconds 500 }
    }
    if ($null -eq $rows) { Log "  WARNING: could not read $csvPath"; return $null }
    return , $rows
}
# the rows of $tag made since the campaign's first start ($script:since, state.json "_since"; an
# older state file has none: every row counts, as before)
$script:since = ''
function Select-Rows($rows, [string]$tag) {
    return , @($rows | Where-Object { $_ -and $_.tag -and ($_.tag -eq $tag -or $_.tag.StartsWith("$tag#")) -and
        (-not $script:since -or "$($_.date)" -ge $script:since) })
}
function Get-Rows([string]$tag) { $all = Read-AllRows; if ($null -eq $all) { return $null }; return , (Select-Rows $all $tag) }
# Progress of a job from its rows: measured runs (session: after a game's warm-up runs; login:
# after the first row), and how many it needs.
function Get-Progress($job, $rows) {
    $rows = @($rows | Where-Object { $null -ne $_ })
    if ($job.mode -eq 'login') {
        return [pscustomobject]@{ rows = $rows.Count; measured = [Math]::Max(0, $rows.Count - 1); need = $job.runs }
    }
    $m = @($rows | Where-Object { [int]"0$($_.run_in_proc)" -gt $job.warmup }).Count
    return [pscustomobject]@{ rows = $rows.Count; measured = $m; need = $job.runs * $job.sessions }
}

# --- the game --------------------------------------------------------------------------------
Add-Type -Namespace Bench -Name Power -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags);
'@
function Stay-Awake { [void][Bench.Power]::SetThreadExecutionState([uint32]2147483651) } # 0x80000003: CONTINUOUS | SYSTEM | DISPLAY
function Get-Wow { if ($FakeGame) { return $null }; Get-Process -Name WoW -ErrorAction SilentlyContinue }
function Wait-Minutes([double]$m) {
    if ($FakeGame) { return }
    $until = (Get-Date).AddMinutes($m)
    while ((Get-Date) -lt $until) { Stay-Awake; Start-Sleep -Seconds 20 }
}
function Stop-Game([string]$why) {
    if ($FakeGame) { Log "  (test) game stopped: $why"; return }
    # by name, retried (a lookup by name can miss while other processes start or end), and
    # the game this script started by its id
    $w = @()
    for ($i = 0; $i -lt 3 -and -not $w.Count; $i++) { $w = @(Get-Wow); if (-not $w.Count) { Start-Sleep -Milliseconds 300 } }
    if ($script:wowId) {
        $p = Get-Process -Id $script:wowId -ErrorAction SilentlyContinue
        if ($p -and -not ($w | Where-Object { $_.Id -eq $p.Id })) { $w += $p }
    }
    if ($w.Count) { Log "  killing the game ($why)" }
    foreach ($p in $w) {
        # its crash dialog (WerFault -p <pid>) first, then the game
        try {
            Get-CimInstance Win32_Process -Filter "Name='WerFault.exe'" -ErrorAction SilentlyContinue |
                Where-Object { $_.CommandLine -match "-p\s+$($p.Id)\b" } |
                ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
        } catch {}
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    }
    Get-Process -Name VanillaFixes -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    for ($i = 0; $i -lt 30 -and (Get-Wow); $i++) { Start-Sleep -Seconds 1 }
    Start-Sleep -Seconds 3 # files let go
}
function Save-FailLog([string]$label) {
    if (Test-Path $gameLog) {
        $dst = Join-Path $dir ('fail_{0:yyyyMMdd_HHmmss}_{1}.log' -f (Get-Date), ($label -replace '[^\w\-\.]', '_'))
        try { Copy-Item -Force $gameLog $dst; Log "  ducielperf.log kept as $(Split-Path -Leaf $dst)" } catch { Log "  could not keep ducielperf.log: $_" }
    }
}
# What this game's ducielperf.log says that ends it at once (new text since the last look;
# the DLL creates the file again at each start, so a shorter file or one older than the
# game is skipped).
$script:logPos = 0
function Read-GameLogNews([datetime]$since) {
    try {
        $fi = Get-Item -LiteralPath $gameLog -ErrorAction Stop
        if ($fi.LastWriteTime -lt $since.AddSeconds(-5)) { return '' }
        if ($fi.Length -lt $script:logPos) { $script:logPos = 0 }
        if ($fi.Length -eq $script:logPos) { return '' }
        $fs = New-Object IO.FileStream($gameLog, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        try {
            $len = [Math]::Min($fs.Length - $script:logPos, 8MB)
            [void]$fs.Seek($fs.Length - $len, [IO.SeekOrigin]::Begin)
            $buf = New-Object byte[] $len
            $n = $fs.Read($buf, 0, $len)
            $script:logPos = $fs.Length
            return [Text.Encoding]::UTF8.GetString($buf, 0, $n)
        } finally { $fs.Dispose() }
    } catch { return '' }
}
# Lines that end a game at once: 'setup' (the segment cannot be measured: the DLL refused its
# window), 'kicked' (logged out to the character screen 3 times; the server, seen 4 Dec).
function Test-GameLogFatal([string]$text) {
    foreach ($l in ($text -split "`n")) {
        if ($l -match 'netplay: benchmark not started: (.*)$') { return @('setup', $Matches[1].Trim()) }
        # older DLLs log the plan's refusal without "benchmark not started"
        if ($l -match 'netplay: (\S+\.bin: (the recording has fewer marked fights|the start mark is before|the window is empty|no world entry|not a netrec file).*)$') {
            return @('setup', $Matches[1].Trim())
        }
        if ($l -match 'netplay: autologin: back at the glue screens after') { return @('kicked', 'logged out to the character screen after each world entry (3 times)') }
    }
    return $null
}

# One game: start it, watch bench_runs.csv for $want new rows tagged $tag and ducielperf.log
# for what stops it. Returns the rows it added and why it ended ('ok', 'stall', 'setup',
# 'kicked', 'nostart', 'exit').
function Invoke-Game($job, [int]$want, [string]$label) {
    if (Get-Wow) { Stop-Game 'left over from before' }
    $rows = Get-Rows $job.tag; $rows0 = if ($null -eq $rows) { 0 } else { @($rows).Count }
    $launcher = Join-Path $Game 'maximize-wow.ps1'
    Log "  start: $label ($want run(s) to make, $rows0 row(s) already)"
    $t0 = Get-Date
    $script:logPos = 0
    if ($FakeGame) {
        # tests: the script writes the rows and ducielperf.log as the DLL would, then ends
        & $FakeGame -Game $Game | Out-Null
        $r = Get-Rows $job.tag
        $got = if ($null -ne $r) { @($r).Count - $rows0 } else { 0 }
        $why = if ($got -ge $want) { 'ok' } else { 'exit' }
        $fatal = Test-GameLogFatal (Read-GameLogNews $t0.AddSeconds(-10))
        if ($fatal) { Log "  the game cannot go on: $($fatal[1])"; $why = $fatal[0] }
        Log "  game ended with $got new row(s)"
        if ($got -lt $want) { Save-FailLog $label }
        return @($got, $why)
    }
    Start-Process powershell -WindowStyle Hidden -WorkingDirectory $Game `
        -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$launcher`"")
    $wow = $null
    while (-not $wow) {
        if (((Get-Date) - $t0).TotalSeconds -gt 120) { Log '  the game did not start in 120 s'; Stop-Game 'no start'; return @(0, 'nostart') }
        Start-Sleep -Milliseconds 500
        $wow = @(Get-Wow) | Select-Object -First 1
    }
    # followed by its process id; gone only after 3 looks in a row (15 s) say so: a lookup by
    # name once said "gone" while the game was still at the character screen (2 Dec test)
    $wowId = $wow.Id; $script:wowId = $wowId
    Log "  game process $wowId"
    $stall = [Math]::Max($StallMin, 2 * $job.seg.run_s / 60 + 2)
    $firstStall = $stall + 7 # the first row also waits for the start, login, world load and save state
    $missing = 0
    $last = Get-Date
    $got = 0
    $why = 'exit'
    # the rows are counted every 15 s (the file's write time is not a reliable signal: Windows
    # updates it late, and a row written just before the game ended was missed that way)
    $tick = 0
    while ($true) {
        Stay-Awake
        Start-Sleep -Seconds 5
        $alive = $null -ne (Get-Process -Id $wowId -ErrorAction SilentlyContinue)
        if ((++$tick % 3) -eq 0 -or -not $alive) {
            $r = Get-Rows $job.tag
            if ($null -ne $r) {
                $n = @($r).Count - $rows0
                if ($n -gt $got) { $got = $n; $last = Get-Date; Log "  run $got of $want done" }
            }
            $fatal = Test-GameLogFatal (Read-GameLogNews $t0)
            if ($fatal) {
                Log "  the game cannot go on: $($fatal[1])"
                Save-FailLog $label
                Stop-Game $fatal[0]
                $why = $fatal[0]
                break
            }
        }
        if ($alive) { $missing = 0 } elseif (++$missing -ge 3) { break }
        $limit = if ($got -eq 0) { $firstStall } else { $stall }
        if (((Get-Date) - $last).TotalMinutes -gt $limit) {
            Log ("  no new result for {0:N0} min: stuck" -f $limit)
            Save-FailLog $label
            Stop-Game 'stalled'
            $why = 'stall'
            break
        }
        if ($got -ge $want -and ((Get-Date) - $last).TotalSeconds -gt 90) { Stop-Game 'all runs done but still open'; break }
    }
    Start-Sleep -Seconds 2
    $r = Get-Rows $job.tag # once more: the last row may have come with the exit
    if ($null -ne $r) { $n = @($r).Count - $rows0; if ($n -gt $got) { $got = $n; Log "  run $got of $want done" } }
    if ($got -ge $want) { $why = 'ok' }
    Log ("  game ended after {0:N0} s with {1} new row(s)" -f ((Get-Date) - $t0).TotalSeconds, $got)
    if ($got -lt $want -and $why -eq 'exit') { Save-FailLog $label }
    Start-Sleep -Seconds 3
    return @($got, $why)
}

# --- state -----------------------------------------------------------------------------------
# state.json: { "_since": "<first start>", "<tag>": { "status": "pending|running|done|skipped", "note": "..." } }
function Load-State {
    $h = @{}
    if ($Restart -or -not (Test-Path $statePath)) { $script:since = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss'); return $h }
    foreach ($p in (Get-Content -Raw $statePath | ConvertFrom-Json).PSObject.Properties) {
        if ($p.Name -eq '_since') { $script:since = "$($p.Value)"; continue }
        $h[$p.Name] = [pscustomobject]@{ status = "$($p.Value.status)"; note = "$(Get-Prop $p.Value 'note')" }
    }
    return $h
}
function Save-State {
    $o = [ordered]@{}
    if ($script:since) { $o['_since'] = $script:since }
    foreach ($k in ($state.Keys | Sort-Object)) {
        $o[$k] = [ordered]@{ status = $state[$k].status }
        if ($state[$k].note) { $o[$k]['note'] = $state[$k].note }
    }
    [IO.File]::WriteAllText($statePath, ($o | ConvertTo-Json), $enc)
}
function Get-Status($job) { if ($state.ContainsKey($job.tag)) { return $state[$job.tag].status } else { return 'pending' } }
function Set-Status($job, [string]$st, [string]$note = '') {
    $state[$job.tag] = [pscustomobject]@{ status = $st; note = $note }
    Save-State
}

# Balanced order (same as the DLL's variantForRun): from the last run, forward then backward cycles.
function Get-VariantForRun([int]$runsLeft, [int]$k) {
    if ($k -le 1 -or $runsLeft -lt 0) { return 0 }
    $cycle = [Math]::Floor($runsLeft / $k); $pos = $runsLeft % $k
    if ($cycle % 2) { return $k - 1 - $pos } else { return $pos }
}

# The variants' order for game $g (0: the first game of the experiment that made rows): indexes
# into $job.explicit, written in that order on bench.txt's variants line (the DLL's balanced
# cycles then go through them). The 5 Dec night had the same order in both games of each
# experiment: with the frame time falling over the first 15 min, the variants in the middle
# of the order always got the faster runs.
#   rotate   game g starts at variant g*k/sessions (a Latin square when sessions = k; games
#            beyond "sessions", after a failure, one further)
#   reverse  every other game backward;  shuffle: seeded by the tag and g;  same: as written
function Get-GameOrder($job, [int]$g) {
    $k = @($job.explicit).Count
    $idx = [int[]]@(0..($k - 1))
    if ($k -lt 2) { return , $idx }
    switch ($job.game_order) {
        'same' { return , $idx }
        'reverse' { if ($g % 2) { [array]::Reverse($idx) }; return , $idx }
        'shuffle' {
            $seed = 0; foreach ($c in $job.tag.ToCharArray()) { $seed = ($seed * 31 + [int]$c) % 1000003 }
            $rnd = New-Object Random ($seed + 7919 * $g)
            for ($i = $k - 1; $i -gt 0; $i--) { $j = $rnd.Next($i + 1); $t = $idx[$i]; $idx[$i] = $idx[$j]; $idx[$j] = $t }
            return , $idx
        }
        default {
            $s = [Math]::Max(1, $job.sessions)
            $off = ([int][Math]::Floor(($g % $s) * $k / [double]$s) + [int][Math]::Floor($g / $s)) % $k
            return , [int[]]@(for ($i = 0; $i -lt $k; $i++) { ($i + $off) % $k })
        }
    }
}
# The time between two runs of a game for $job's segment, from rows made before this campaign
# (the same tag, or the segment's other experiments, same recording): the median spacing of
# consecutive runs; else the segment's run_s.
function Get-RunPeriod($job, $rows) {
    $mine = @($rows | Where-Object { $_ -and $_.file -eq $job.seg.recording -and $_.tag -and
        ($_.tag -eq $job.tag -or ($job.seg.name -and $_.tag.StartsWith("$($job.seg.name).")) -and -not $_.tag.Contains('#')) -and
        (-not $script:since -or "$($_.date)" -lt $script:since) })
    $d = @()
    for ($i = 1; $i -lt $mine.Count; $i++) {
        $a = $mine[$i - 1]; $b = $mine[$i]
        if ($a.tag -ne $b.tag -or [int]"0$($b.run_in_proc)" -ne [int]"0$($a.run_in_proc)" + 1) { continue }
        try {
            $s = ([datetime]::ParseExact($b.date, 'yyyy-MM-dd HH:mm:ss', $inv) - [datetime]::ParseExact($a.date, 'yyyy-MM-dd HH:mm:ss', $inv)).TotalSeconds
            if ($s -gt 0) { $d += $s }
        } catch {}
    }
    if ($d.Count -lt 3) { return @($job.seg.run_s, 'run_s') }
    $d = @($d | Sort-Object)
    return @($d[[int][Math]::Floor($d.Count / 2)], "$($d.Count) earlier runs")
}
# The experiment's settings, the experiment's first, then the segment's, then the campaign's.
function Get-Opt($job, [string]$key) {
    foreach ($o in @($job.e, $job.seg.raw, $camp)) { $v = Get-Prop $o $key; if ($null -ne $v -and "$v" -ne '') { return $v } }
    return $null
}

# --- checks ----------------------------------------------------------------------------------
$problems = @()
if (-not (Test-Path $cfgPath)) { throw "no $cfgPath" }
foreach ($s in $segs) {
    if (-not (Test-Path (Join-Path $Game "Replays\$($s.recording)"))) {
        throw "segment '$($s.name)': recording '$($s.recording)' not found in $Game\Replays"
    }
}
$dxvk = Join-Path $Game 'dxvk.conf'
if (-not ((Test-Path $dxvk) -and (Select-String -Path $dxvk -Pattern '^\s*d3d9\.presentInterval\s*=\s*0' -Quiet))) {
    $problems += 'dxvk.conf has no d3d9.presentInterval = 0: frames are capped by vsync, every run will read 16.67 ms'
}
$wtf = Join-Path $Game 'WTF\Config.wtf'
if ((Test-Path $wtf) -and (Select-String -Path $wtf -Pattern 'SET scriptProfile "1"' -Quiet)) {
    $problems += 'Config.wtf has scriptProfile 1 (script time ~40% higher, runs flagged lua_hook=1)'
}
# programs that load the GPU or the CPU unevenly: in the 2 Dec test, with Discord, NVIDIA
# Broadcast and a browser open, three runs of one fight read 8.8, 12.3 and 10.2 ms (gpuFrame
# 3.3-6.4 ms) against 6.73-6.76 ms for 13 runs with the computer idle
$noisy = @('NVIDIA Broadcast', 'Discord', 'brave', 'chrome', 'firefox', 'msedge', 'opera', 'obs64', 'Spotify', 'vlc', 'mpc-hc64', 'steamwebhelper')
$running = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $noisy -contains $_.ProcessName } | ForEach-Object { $_.ProcessName } | Sort-Object -Unique)
if ($running.Count) { $problems += "running: $($running -join ', '): close them for steady numbers (GPU / CPU load from other programs varies the frame time by tens of percent)" }
foreach ($j in $jobs) {
    $j | Add-Member -NotePropertyName explicit -NotePropertyValue (Get-ExplicitVariants $j) # syntax and values checked now, not at 3 am
    $k2 = 2 * @($j.explicit).Count
    if ($j.mode -eq 'session' -and ($j.runs % $k2)) { $problems += "$($j.tag): $($j.runs) runs a game is not a multiple of $k2 (2 x the variants): the order is balanced over each $k2 runs" }
    if ($j.runs -lt 1) { throw "experiment $($j.tag): runs must be at least 1" }
}

# --- the plan --------------------------------------------------------------------------------
$state = Load-State
$allRows = Read-AllRows
if ($null -eq $allRows) { $allRows = @() }
# the warm-up of each game (session mode) and the variants' order from game to game
foreach ($j in $jobs) {
    $go = "$(Get-Opt $j 'game_order')"
    if ($go -and $go -notin @('rotate', 'reverse', 'shuffle', 'same')) { throw "experiment $($j.tag): game_order '$go' (rotate, reverse, shuffle or same)" }
    if ($go) { $j.game_order = $go }
    $pr = Get-RunPeriod $j $allRows
    $j.period = [double]$pr[0]
    if ($j.mode -ne 'session') { continue }
    $wr = Get-Opt $j 'warmup_runs'; $ws = Get-Opt $j 'warmup_s'
    if ($null -ne $wr) { $j.warmup = [Math]::Max(1, [int]$wr) }
    elseif ($null -ne $ws -and [double]$ws -gt 0) {
        # the runs that start in the first warmup_s seconds of measuring: run i starts at (i - 1) x period
        $j.warmup_s = [double]$ws
        $j.warmup = [Math]::Max(1, [int][Math]::Ceiling([double]$ws / $j.period))
    }
    $j | Add-Member -NotePropertyName period_from -NotePropertyValue $pr[1]
}
# seconds left for a job, from its rows
function Get-JobSecondsLeft($job, $prog) {
    $left = [Math]::Max(0, $prog.need - $prog.measured)
    if ($job.mode -eq 'login') { return ($left + $(if ($prog.rows -eq 0) { 1 } else { 0 })) * $job.seg.login_run_s }
    $games = [Math]::Ceiling($left / [double][Math]::Max(1, $job.runs))
    return ($left + $games * $job.warmup) * $job.period + $games * 90
}
# the addon profile: the reference, and the check before the night and before each game
$script:addonRef = $null
$script:refused = $false
if ($addonsCfg) {
    if (-not $addonChar) { throw "`"addons`": no `"character`" (<account>/<realm>/<character>, the bench character)" }
    $refPath = "$(Get-Prop $addonsCfg 'reference')"
    if ($refPath) {
        if (-not [IO.Path]::IsPathRooted($refPath)) { $refPath = Join-Path (Split-Path -Parent (Resolve-Path $Campaign)) $refPath }
        $script:addonRef = Read-AddonReference $refPath
    }
}
# Returns @(fingerprint, ok, as the reference); '' when the campaign has no "addons". A mismatch
# is logged loudly; with "on_mismatch": "refuse" it is not ok.
function Test-AddonProfile([string]$when) {
    if (-not $addonsCfg) { return @('', $true, $false) }
    $cur = Get-AddonProfile ''
    if (-not $script:addonRef) { return @($cur.fingerprint, $true, $false) }
    $diff = Compare-AddonProfile $script:addonRef[0] $cur $script:addonRef[1]
    if (-not $diff.Count) { return @($cur.fingerprint, $true, $true) }
    $refFp = if ($script:addonRef[1]) { 'its AddOns.txt' } else { $script:addonRef[0].fingerprint }
    $head = if ($addonMode -eq 'refuse') { 'ERROR' } else { 'WARNING' }
    Log "$($head): $when, $addonChar's addons are not the reference's (profile $($cur.fingerprint), reference $refFp), $($diff.Count) difference(s):"
    foreach ($d in ($diff | Select-Object -First 30)) { Log "  $head   $d" }
    if ($addonMode -eq 'refuse') {
        Log "$($head): no game started (`"on_mismatch`": `"refuse`"): put the addons back as in the reference, or `"on_mismatch`": `"warn`""
        return @($cur.fingerprint, $false, $false)
    }
    return @($cur.fingerprint, $true, $false)
}
$total = 0
Log "campaign $name ($Campaign): $($segs.Count) segment(s), $($jobs.Count) experiment(s), order $order, stops launching at $($deadline.ToString('HH:mm'))"
Log "  rows counted from $($script:since)$(if (-not $script:since) { 'the start (an older state file)' })"
foreach ($p in $problems) { Log "WARNING: $p" }
$addonCheck = Test-AddonProfile 'before the night'
if ($addonsCfg) { Log "  addon profile $($addonCheck[0]) ($addonChar)$(if ($addonCheck[2]) { ': as the reference' } elseif (-not $script:addonRef) { ' (no reference: recorded only)' })" }
foreach ($s in $segs) {
    $mine = @($jobs | Where-Object { $_.seg -eq $s })
    if (-not $mine.Count) { continue }
    if ($s.name) { Log "  segment $($s.name): $($s.recording), $($s.where)$(if ($s.note) { " - $($s.note)" })" }
    foreach ($j in $mine) {
        $prog = Get-Progress $j (Select-Rows $allRows $j.tag)
        $st = Get-Status $j
        $sec = if ($st -in @('done', 'skipped')) { 0 } else { Get-JobSecondsLeft $j $prog }
        $total += $sec
        $games = if ($j.mode -eq 'login') { "$($j.runs)+1 games" } else { "$($j.sessions) game(s)" }
        Log ("    {0,-30} {1,-7} {2,3} run(s), {3,-11} {4,4:N0} min  [{5}, {6}/{7} measured]  {8}" -f $j.tag, $j.mode, $j.runs,
            $games, ($sec / 60), $st, $prog.measured, $prog.need, (@($j.e.variants) -join ' | '))
        if ($j.mode -eq 'session') {
            Log ("      warm-up {0} run(s) a game{1}; a run every {2:N0} s ({3}); order {4}{5}" -f $j.warmup,
                $(if ($null -ne $j.warmup_s) { " (warmup_s $($j.warmup_s))" } else { '' }), $j.period, $j.period_from, $j.game_order,
                $(if ($s.reference) { '; the reference segment' } else { '' }))
        }
    }
}
Log ("about {0:N1} h for what is left ({1:N1} h available)" -f ($total / 3600), $Hours)
# for bench-analyze.py: each experiment's segment, mode and variants as the DLL / the tag will
# name them (one file per experiment: a later -Only run does not drop the others)
if (-not $DryRun) {
    foreach ($j in $jobs) {
        $m = [ordered]@{ name = $j.tag; order = $j.order; experiment = "$($j.e.name)"; segment = $j.seg.name; recording = $j.seg.recording
            window = $j.seg.where; window_start_s = $j.seg.start; note = $j.seg.note; mode = $j.mode
            short = @($j.e.variants); explicit = @($j.explicit | ForEach-Object { Format-Variant $_ })
            runs = $j.runs; sessions = $j.sessions; warmup_runs = $j.warmup; warmup_s = $j.warmup_s; run_period_s = $j.period
            game_order = $j.game_order; reference = $j.seg.reference }
        [IO.File]::WriteAllText((Join-Path $dir "variants_$($j.tag).json"), ($m | ConvertTo-Json -Depth 5), $enc)
    }
}
if ($DryRun) { exit 0 }
if (Get-Wow) { Write-Host 'The game is running: close it first.'; exit 1 }
if (-not $addonCheck[1]) { exit 2 }
Save-State # the campaign's start (_since)

if (-not (Test-Path $cfgBackup) -or $Restart) { Copy-Item -Force $cfgPath $cfgBackup }   # a resumed campaign keeps the first backup
if ((Test-Path $benchTxt) -and (-not (Test-Path $benchBackup) -or $Restart)) { Copy-Item -Force $benchTxt $benchBackup }
Stay-Awake

$netplay = [ordered]@{ netplay = 1; netplay_autologin = 1; netplay_exit = 1; netplay_cursor = 1 }
# campaign_<name>\games.csv: one line a game (for the report: each game's addon profile and order)
$gamesCsv = Join-Path $dir 'games.csv'
function Add-GameRecord($job, [datetime]$t0, [int]$game, [string]$orderText, [string]$fp, $res) {
    if (-not (Test-Path $gamesCsv)) { [IO.File]::WriteAllText($gamesCsv, "start,end,tag,game,order,warmup_runs,profile,rows,result`r`n", $enc) }
    $l = @($t0.ToString('yyyy-MM-dd HH:mm:ss'), (Get-Date).ToString('yyyy-MM-dd HH:mm:ss'), $job.tag, $game, $orderText, $job.warmup, $fp, $res[0], $res[1]) -join ','
    [IO.File]::AppendAllText($gamesCsv, $l + "`r`n", $enc)
}
# One game of $job (login: one run). Returns 'progress', 'done', 'fail', 'setup', 'addons'.
function Invoke-Block($job) {
    $rows = Get-Rows $job.tag
    if ($null -eq $rows) { return 'fail' }
    $prog = Get-Progress $job $rows
    if ($prog.measured -ge $prog.need) { return 'done' }
    $explicit = $job.explicit
    $k = $explicit.Count
    $ac = Test-AddonProfile "before a game of $($job.tag)"
    if (-not $ac[1]) { return 'addons' }
    $t0 = Get-Date
    if ($job.mode -eq 'login') {
        # one run per game; the warm-up first (variant of the highest runs-left), then balanced
        $want = $job.runs + 1
        $done = $prog.rows
        $left = $want - 1 - $done
        $vh = $explicit[(Get-VariantForRun $left $k)]
        $v = Format-Variant $vh
        $extra = [ordered]@{}; foreach ($kk in $netplay.Keys) { $extra[$kk] = $netplay[$kk] }
        $extra['netplay_runs'] = 1; $extra['netplay_session'] = 0
        foreach ($kk in $vh.Keys) { $extra[$kk] = $vh[$kk] }
        Write-SessionCfg $job $extra
        Write-BenchTxt $job.seg '' "$($job.tag)#$v"
        $res = Invoke-Game $job 1 "$($job.tag) run $($done + 1)/$want [$v]$(if ($ac[0]) { " (addons $($ac[0]))" })"
        Add-GameRecord $job $t0 ($done + 1) "$(Get-VariantForRun $left $k)" $ac[0] $res
        $ok = $res[0] -gt 0
    } else {
        # the warm-up runs, then the measured runs this experiment still needs (at most "runs")
        $runs = [Math]::Min($job.runs, $prog.need - $prog.measured)
        $rowsWant = $runs + $job.warmup
        # the variants in this game's order (games that made rows so far: their first rows)
        $g = @($rows | Where-Object { $_.run_in_proc -eq '1' }).Count
        $perm = Get-GameOrder $job $g
        $line = if ($k -ge 2) { 'variants: ' + (($perm | ForEach-Object { Format-Variant $explicit[$_] }) -join ' | ') } else { '' }
        # the game starts with each key at a non-zero value some variant gives it, so its
        # code is installed (a hook not installed at startup cannot be switched on live);
        # the DLL then sets each run's variant, every key explicit
        $launch = [ordered]@{}
        foreach ($vh in $explicit) { foreach ($kk in $vh.Keys) { if (($vh[$kk] -ne '0' -or $k -eq 1) -and -not $launch.Contains($kk)) { $launch[$kk] = $vh[$kk] } } }
        $extra = [ordered]@{}; foreach ($kk in $launch.Keys) { $extra[$kk] = $launch[$kk] }
        foreach ($kk in $netplay.Keys) { $extra[$kk] = $netplay[$kk] }
        $extra['netplay_runs'] = $rowsWant; $extra['netplay_session'] = 1
        Write-SessionCfg $job $extra
        Write-BenchTxt $job.seg $line $job.tag
        $gameNo = [Math]::Floor($prog.measured / [Math]::Max(1, $job.runs)) + 1
        $orderText = ($perm | ForEach-Object { "$_" }) -join ' '
        if ($k -ge 2) { Log "  order of this game ($($job.game_order), game $($g + 1)): $(($perm | ForEach-Object { @($job.e.variants)[$_] }) -join ' | ')" }
        $res = Invoke-Game $job $rowsWant "$($job.tag) game $gameNo/$($job.sessions) ($($job.warmup) warm-up + $runs)$(if ($ac[0]) { ", addons $($ac[0])" })"
        Add-GameRecord $job $t0 ($g + 1) $orderText $ac[0] $res
        $ok = $res[0] -ge $job.warmup + 1 # the warm-up and at least one measured run
        $after = Get-Rows $job.tag
        if ($null -ne $after) {
            $bad = @($after | Where-Object { $_.variant_ok -eq '0' } | ForEach-Object { $_.variant } | Sort-Object -Unique)
            if ($bad.Count) { Log "  WARNING: not applied live (rows dropped by the analysis): $($bad -join '; ')" }
        }
    }
    if ($res[1] -eq 'setup') { return 'setup' }
    if ($res[1] -eq 'kicked' -and -not $ok) { return 'kicked' }
    # a time window read by an older DLL is fight 1: its rows have no window_start_s
    if ($job.seg.timed -and $res[0] -gt 0) {
        $all = Get-Rows $job.tag
        $new = if ($all -and @($all).Count) { @($all)[-1] } else { $null }
        if ($null -ne $new -and -not $new.window_start_s) {
            Log "  ERROR: this ducielperf.dll does not know time windows (no window_start_s column): it measured the first marked fight"
            return 'setup'
        }
        if ($null -ne $new -and [Math]::Abs([double]::Parse($new.window_start_s, $inv) - $job.seg.start) -gt 2) {
            Log "  WARNING: the window started at $($new.window_start_s) s, not $($job.seg.start) s (a world change before it?)"
        }
    }
    if ($ok) { return 'progress' } else { return 'fail' }
}

function Invoke-BlockSafe($job) {
    try { return (Invoke-Block $job) }
    catch {
        # whatever went wrong (a file held by another program...), the night goes on
        Log "  ERROR: $($_.Exception.Message) (at line $($_.InvocationInfo.ScriptLineNumber))"
        if (Get-Wow) { Stop-Game 'after an error' }
        return 'fail'
    }
}
# the pauses after games logged out at each world entry, in minutes ("kick_pause_min"); the
# count goes back to 0 after a game that makes progress
$kickPauses = @(30, 60, 60)
$kp = Get-Prop $camp 'kick_pause_min'
if ($null -ne $kp) { $kickPauses = @(@($kp) | ForEach-Object { [double]$_ } | Where-Object { $_ -gt 0 }) }
$script:kicks = 0
function Add-PauseRecord($job, [double]$m) {
    if (-not (Test-Path $gamesCsv)) { [IO.File]::WriteAllText($gamesCsv, "start,end,tag,game,order,warmup_runs,profile,rows,result`r`n", $enc) }
    $t = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss')
    [IO.File]::AppendAllText($gamesCsv, (@($t, $t, $job.tag, '', '', '', '', ('{0:0}' -f $m), 'pause') -join ',') + "`r`n", $enc)
}
$globalFails = 0
try {
    foreach ($j in $jobs) { if ((Get-Status $j) -eq 'running') { Set-Status $j 'pending' } } # an interrupted campaign
    $round = 0
    $lastJob = $null
    while ($true) {
        $pending = @($jobs | Where-Object { (Get-Status $_) -notin @('done', 'skipped') })
        if (-not $pending.Count) { Log 'every experiment done or skipped'; break }
        if ((Get-Date) -gt $deadline) { Log "time is up: $(($pending | ForEach-Object { $_.tag }) -join ', ') not finished"; break }
        # interleave: one game of each experiment a round, segments forward then backward
        $list = if ($order -eq 'sequential') { @($pending[0]) } elseif ($round % 2) { @($pending[($pending.Count - 1)..0]) } else { $pending }
        if ($order -ne 'sequential') { Log "round $($round + 1): $(($list | ForEach-Object { $_.tag }) -join ', ')" }
        foreach ($j in $list) {
            if ((Get-Status $j) -in @('done', 'skipped')) { continue }
            if ((Get-Date) -gt $deadline) { break }
            # failed games in a row (any experiment): wait before the next, longer each time;
            # after one failure the next experiment starts at once, unless it is the same one
            if ($globalFails -ge 2 -or ($globalFails -eq 1 -and $j -eq $lastJob)) {
                $wait = @(2, 5, 10, 20, 30)[[Math]::Min([Math]::Max($globalFails - 1, 0), 4)]
                Log "  $globalFails failed game(s) in a row: waiting $wait min"
                Wait-Minutes $wait
                if ((Get-Date) -gt $deadline) { break }
            }
            Set-Status $j 'running'
            Log "experiment $($j.tag) ($($j.mode); $($j.seg.recording), $($j.seg.where)): $(@($j.e.variants) -join ' | ')"
            $lastJob = $j
            # a turn is one game; a login experiment (one run a game) makes its runs over
            # "sessions" turns: (runs + 1) / sessions games a turn
            $games = if ($j.mode -eq 'login' -and $order -ne 'sequential') { [Math]::Ceiling(($j.runs + 1) / [double]$j.sessions) } else { 1 }
            for ($g = 0; $g -lt $games; $g++) {
                $r = Invoke-BlockSafe $j
                # logged out at each world entry (4 Dec, 05:10-09:14: the server, every
                # experiment): the next experiment would be kicked too. The whole campaign
                # pauses (kick_pause_min), then the same experiment again; a failure of its
                # own only when the kicks go on after the last pause.
                while ($r -eq 'kicked') {
                    if ($script:kicks -ge $kickPauses.Count) {
                        Log "  KICKED again after $($kickPauses.Count) pause(s): counted as a failed game of $($j.tag)"
                        $r = 'fail'; break
                    }
                    $m = [double]$kickPauses[$script:kicks]; $script:kicks++
                    $left = ($deadline - (Get-Date)).TotalMinutes
                    if ($left -le 0) { $r = 'time'; break }
                    $m = [Math]::Min($m, $left)
                    Log ("  KICKED: logged out to the character screen at each world entry (server side?): the whole campaign pauses {0:N0} min (pause {1} of {2}), then {3} again" -f $m, $script:kicks, $kickPauses.Count, $j.tag)
                    Add-PauseRecord $j $m
                    Wait-Minutes $m
                    if ((Get-Date) -gt $deadline) { Log '  time is up during the pause'; $r = 'time'; break }
                    $r = Invoke-BlockSafe $j
                }
                if ($r -eq 'progress') { $script:kicks = 0 }
                if ($r -ne 'progress' -or (Get-Date) -gt $deadline) { break }
            }
            if ($r -eq 'time') { Set-Status $j 'pending'; break }
            if ($r -eq 'addons') { $script:refused = $true; Set-Status $j 'pending'; break }
            switch ($r) {
                'progress' { $globalFails = 0; $j.fails = 0 }
                'done' { }
                'setup' {
                    $globalFails = 0
                    # the window cannot be measured: the segment's other experiments neither
                    foreach ($o in @($jobs | Where-Object { $_.seg -eq $j.seg -and (Get-Status $_) -ne 'done' })) {
                        Set-Status $o 'skipped' "segment $($j.seg.name): the DLL refused the window ($($j.seg.where))"
                        Log "  $($o.tag): skipped (the segment's window cannot be measured)"
                    }
                }
                default {
                    $globalFails++; $j.fails++
                    if ($j.fails -ge $MaxFailures) {
                        Log "  $($j.fails) failed games in a row: $($j.tag) skipped"
                        Set-Status $j 'skipped' "$($j.fails) failed games in a row"
                    }
                }
            }
            if ((Get-Status $j) -eq 'running') {
                $rows = Get-Rows $j.tag
                $prog = if ($null -ne $rows) { Get-Progress $j $rows } else { $null }
                if ($null -ne $prog -and $prog.measured -ge $prog.need) { Set-Status $j 'done' } else { Set-Status $j 'pending' }
                if ($null -ne $prog) { Log "  $($j.tag): $(Get-Status $j), $($prog.measured)/$($prog.need) measured run(s)" }
            }
            if ($order -eq 'sequential') { break }
        }
        if ($script:refused) { Log 'campaign stopped: the addon profile is not the reference'; break }
        $round++
    }
} finally {
    if (Get-Wow) { Stop-Game 'campaign ending' }
    foreach ($j in $jobs) { if ((Get-Status $j) -eq 'running') { Set-Status $j 'pending' } }
    Restore-Files
    [void][Bench.Power]::SetThreadExecutionState([uint32]2147483648)
    Log "campaign ended; ducielperf.cfg and bench.txt put back. State: $statePath"
    $py = Get-Command python -ErrorAction SilentlyContinue
    $an = Join-Path $PSScriptRoot 'bench-analyze.py'
    if ($py -and (Test-Path $an)) {
        $out = Join-Path $dir 'report.md'
        & $py.Source $an --dir $dir --csv $csvPath --out $out 2>&1 | ForEach-Object { Log "  analyze: $_" }
        Log "report: $out"
    }
}
if ($script:refused) { exit 2 }
