#!/usr/bin/env python3
"""Benchmark campaign analysis (docs/bench-campaign.md). Standard library only.

    python tools/bench-analyze.py --dir D:\\OctoWoW\\Replays\\Results\\campaign_v1-defaults
    python tools/bench-analyze.py --dir <campaign dir> --csv <bench_runs.csv> --out report.md

Reads the campaign's variants_<tag>.json files (written by tools/bench-campaign.ps1; the tag
is <segment>.<experiment>, or the experiment's name in a one-recording campaign) and the rows
of bench_runs.csv with that tag. The report has one part per segment (a recording and the
fight or time window measured in it). For every variant against the
first one (the reference, "base"): the median difference and a 95% bootstrap interval of
the mean difference, for the average frame, the main thread's CPU per frame, the whole
process's CPU per frame, p99, the GC per frame and (one run per game) the world load.

Rows counted: the ones made since the campaign's first start (state.json "_since"), so an
experiment named as in an earlier night does not mix the two.

Rows left out, with the reason counted in the report:
  warm-up     the first warmup_runs runs of each game (session mode; variants_<tag>.json,
              1 by default; the campaign makes warmup_s into runs) or the experiment's
              first run (login mode)
  variant     variant_ok=0: the DLL could not set the variant live
  lua hook    script profiling on (scriptProfile 1): ~40% more script time
  background  the game window was not in front in some frames
  cursor      the mouse moved during the window
  busy        other programs used >= 5% of the cores during the window
  other recording / other window
              the row's file or window start is not the segment's (an older DLL
              reads a time window as the first marked fight)

Also per experiment: the position effect (the frame time of each kept run against its
variant's median, late runs of a game against early ones: what is left of a warm-up or a
drift inside a game), each variant's mean place in the games, the warm-up runs against the
plateau, and the addon profiles of its games (campaign_<name>\\games.csv). A segment marked
"reference" gets a table night by night (every row with its tag in bench_runs.csv).
"""
import datetime
import argparse
import csv
import glob
import json
import os
import random
import statistics
import sys

METRICS = [
    ("avg_ms", "frame ms", 3),
    ("main_cpu_ms", "main CPU ms", 3),
    ("proc_cpu_ms", "process CPU ms", 3),
    ("p99_ms", "p99 ms", 2),
    ("gc_ms", "GC ms", 3),
]
LOAD = ("load_ms", "world load ms", 0)


def fnum(row, key):
    v = row.get(key)
    if v in (None, ""):
        return None
    try:
        return float(v)
    except ValueError:
        return None


def boot_ci(a, b, n=4000, seed=1):
    """95% interval of mean(b) - mean(a) by resampling each group."""
    if len(a) < 2 or len(b) < 2:
        return None
    rnd = random.Random(seed)
    d = []
    for _ in range(n):
        ra = [rnd.choice(a) for _ in a]
        rb = [rnd.choice(b) for _ in b]
        d.append(sum(rb) / len(rb) - sum(ra) / len(ra))
    d.sort()
    return d[int(0.025 * n)], d[int(0.975 * n) - 1]


def label_of(row, mode, explicit=None):
    if explicit is not None and len(explicit) == 1:
        return explicit[0]  # one variant (a reference measurement): no variants line, empty column
    if mode == "login":
        tag = row.get("tag") or ""
        return tag.split("#", 1)[1] if "#" in tag else ""
    return row.get("variant") or ""


def ipos(row):
    try:
        return int(row.get("run_in_proc") or 0)
    except ValueError:
        return 0


def games_of(rows):
    """Game number for each row (rows sorted by date): a new game at run_in_proc 1 or when it goes back."""
    out, g, last = [], -1, None
    for r in rows:
        p = ipos(r)
        if last is None or p <= last:
            g += 1
        out.append(g)
        last = p
    return out


def profile_of(row, games):
    """The addon profile of the game (games.csv) that made this row: same tag, ended within its game."""
    tag = (row.get("tag") or "").split("#", 1)[0]
    d = row.get("date") or ""
    for g in games:
        if g.get("tag") == tag and g.get("start", "") <= d <= g.get("end_slack", g.get("end", "")):
            return g.get("profile") or "?"
    return None


def analyse(exp, rows, games=None):
    mode = exp["mode"]
    explicit = exp["explicit"]
    short = exp["short"]
    warm = int(exp.get("warmup_runs") or 1)
    rows = sorted(rows, key=lambda r: r["date"])
    gno = dict(zip(map(id, rows), games_of(rows)))
    dropped = {}

    def drop(why):
        dropped[why] = dropped.get(why, 0) + 1

    kept = []
    warmups = []
    first_login = True
    rec = exp.get("recording")
    want_start = exp.get("window_start_s")
    for r in rows:
        if rec and r.get("file") and r["file"] != rec:
            drop("other recording")
            continue
        if want_start is not None:
            ws = fnum(r, "window_start_s")
            if ws is None or abs(ws - float(want_start)) > 2:
                drop("other window")
                continue
        if mode == "session" and ipos(r) <= warm:
            drop("warm-up")
            warmups.append(r)
            continue
        if mode == "login" and first_login:
            first_login = False
            drop("warm-up")
            continue
        if r.get("variant_ok") == "0":
            drop("variant")
            continue
        if r.get("lua_hook") == "1":
            drop("lua hook")
            continue
        if (fnum(r, "bg_frames") or 0) > 0:
            drop("background")
            continue
        if (fnum(r, "cursor_fixes") or 0) > 0:
            drop("cursor")
            continue
        if (fnum(r, "other_cpu_pct") or 0) >= 5:
            drop("busy")
            continue
        kept.append(r)

    groups = {i: [] for i in range(len(explicit))}
    unknown = 0
    for r in kept:
        lab = label_of(r, mode, explicit)
        if lab in explicit:
            groups[explicit.index(lab)].append(r)
        else:
            unknown += 1
    if unknown:
        dropped["other label"] = unknown

    metrics = list(METRICS) + ([LOAD] if mode == "login" else [])
    out = {"name": exp["name"], "experiment": exp.get("experiment") or exp["name"], "segment": exp.get("segment") or "",
           "recording": rec or "", "window": exp.get("window") or "", "note": exp.get("note") or "", "mode": mode,
           "rows": len(rows), "dropped": dropped, "variants": [], "warmup_runs": warm if mode == "session" else 1,
           "warmup_s": exp.get("warmup_s"), "game_order": exp.get("game_order") or "", "reference": bool(exp.get("reference"))}
    ref = groups[0]
    for i in range(len(explicit)):
        g = groups[i]
        v = {"short": short[i] if i < len(short) else explicit[i], "explicit": explicit[i], "n": len(g), "m": {}}
        if g and mode == "session":
            v["pos"] = sum(ipos(r) for r in g) / len(g)
        for key, _, _ in metrics:
            xs = [x for x in (fnum(r, key) for r in g) if x is not None]
            rs = [x for x in (fnum(r, key) for r in ref) if x is not None]
            if not xs:
                continue
            m = {"median": statistics.median(xs), "mean": sum(xs) / len(xs),
                 "sd": statistics.stdev(xs) if len(xs) > 1 else 0.0}
            if i and rs:
                rmed = statistics.median(rs)
                m["diff"] = m["median"] - rmed
                m["pct"] = 100.0 * m["diff"] / rmed if rmed else 0.0
                m["ci"] = boot_ci(rs, xs)
            v["m"][key] = m
        out["variants"].append(v)
    # drift: the reference's frame time against its order in the experiment
    rv = [fnum(r, "avg_ms") for r in ref if fnum(r, "avg_ms") is not None]
    if len(rv) >= 4:
        half = len(rv) // 2
        out["drift_pct"] = 100.0 * (statistics.median(rv[half:]) - statistics.median(rv[:half])) / statistics.median(rv)
    if mode == "session":
        out["position"] = position_effect(kept, warmups, explicit, mode, gno)
    if games:
        prof = {}
        for r in kept:
            p = profile_of(r, games)
            if p is not None:
                prof[p] = prof.get(p, 0) + 1
        out["profiles"] = prof
    return out


def position_effect(kept, warmups, explicit, mode, gno):
    """Each kept run's frame time against its variant's median (%), by its place in the game."""
    med = {}
    for lab in explicit:
        xs = [fnum(r, "avg_ms") for r in kept if label_of(r, mode, explicit) == lab and fnum(r, "avg_ms") is not None]
        if xs:
            med[lab] = statistics.median(xs)

    def resid(r):
        m = med.get(label_of(r, mode, explicit))
        a = fnum(r, "avg_ms")
        return None if not m or a is None else 100.0 * (a / m - 1.0)

    pts = [(ipos(r), resid(r), gno.get(id(r), 0)) for r in kept]
    pts = [p for p in pts if p[1] is not None]
    out = {"n": len(pts)}
    if len(pts) >= 4:
        xs = [p[0] for p in pts]
        ys = [p[1] for p in pts]
        mx, my = sum(xs) / len(xs), sum(ys) / len(ys)
        sxx = sum((x - mx) ** 2 for x in xs)
        if sxx > 0:
            out["slope_pct_per_run"] = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
        # early and late halves of each game's kept runs
        early, late = [], []
        for g in set(p[2] for p in pts):
            mine = sorted((p for p in pts if p[2] == g), key=lambda p: p[0])
            h = len(mine) // 2
            early += [p[1] for p in mine[:h]]
            late += [p[1] for p in mine[len(mine) - h:]]
        if early and late:
            out["early_pct"] = statistics.median(early)
            out["late_pct"] = statistics.median(late)
    # the warm-up runs against the plateau (their variant's median over the kept runs)
    wu = {}
    for r in warmups:
        x = resid(r)
        if x is not None:
            wu.setdefault(ipos(r), []).append(x)
    out["warmup_pct"] = {str(k): statistics.median(v) for k, v in sorted(wu.items())}
    return out


def night_of(date):
    """The night a row belongs to: its date 12 h earlier (a run at 03:00 on the 6th is the night of the 5th)."""
    try:
        t = datetime.datetime.strptime(date, "%Y-%m-%d %H:%M:%S")
    except (TypeError, ValueError):
        return ""
    return (t - datetime.timedelta(hours=12)).strftime("%Y-%m-%d")


def nights(exp, rows):
    """The reference segment night by night: its rows (all nights, same tag), analysed night by night."""
    by = {}
    for r in rows:
        by.setdefault(night_of(r.get("date")), []).append(r)
    out = []
    for n in sorted(by):
        if not n:
            continue
        res = analyse(exp, by[n])
        v = res["variants"][0] if res["variants"] else None
        if not v or not v["n"]:
            continue
        out.append({"night": n, "n": v["n"], "avg_ms": v["m"]["avg_ms"]["median"],
                    "main_cpu_ms": v["m"].get("main_cpu_ms", {}).get("median"),
                    "versions": sorted(set(r.get("version") or "" for r in by[n]) - {""})})
    return out


def verdict(m):
    ci = m.get("ci")
    if not ci:
        return "n/a"
    lo, hi = ci
    if hi < 0:
        return "faster"
    if lo > 0:
        return "slower"
    return "no difference seen"


def segments_of(results):
    """[(segment, [results])] in the campaign's order."""
    out = []
    for res in results:
        if not out or out[-1][0] != res.get("segment", ""):
            out.append((res.get("segment", ""), []))
        out[-1][1].append(res)
    return out


def report_events(games, w):
    """Games logged out at each world entry, and the campaign's pauses after them (games.csv)."""
    kicked = [g for g in games or [] if g.get("result") == "kicked"]
    pauses = [g for g in games or [] if g.get("result") == "pause"]
    if not kicked and not pauses:
        return
    mins = sum(float(g.get("rows") or 0) for g in pauses)
    w("**Logged out to the character screen at each world entry**: %d game(s) (%s); the whole campaign "
      "paused %d time(s), %.0f min in all (%s).\n\n" % (
          len(kicked), ", ".join("%s at %s" % (g["tag"], g["start"][11:16]) for g in kicked) or "none",
          len(pauses), mins, ", ".join("%s %s min" % (g["start"][11:16], g.get("rows")) for g in pauses) or "none"))


def report(results, out, games=None):
    w = out.write
    w("# Benchmark campaign report\n\n")
    report_events(games, w)
    w("Each variant against the experiment's first one (base). diff = median of the variant - median of base "
      "(negative: the variant is faster); 95% CI: bootstrap of the mean difference. For a leave-one-out variant "
      "(`feature=0`), a positive diff is the feature's gain. Compare variants within a segment only: each "
      "segment is another recording or another part of one.\n\n")
    parts = segments_of(results)
    if len(parts) > 1:
        w("Segments: %s.\n\n" % ", ".join(
            "**%s** (%s, %s)" % (seg, res[0]["recording"], res[0]["window"]) for seg, res in parts))
    for seg, res in parts:
        if seg:
            first = res[0]
            w("## %s: %s, %s%s\n\n" % (seg, first["recording"], first["window"],
                                        " (%s)" % first["note"] if first.get("note") else ""))
        report_table(res, w)
        for r in res:
            if r.get("reference"):
                report_nights(r, w)
    w("Notes: in session mode both arms have the feature's code installed (switched live), so a "
      "leave-one-out measures 'on' against 'installed but off'. The world load (load_ms) is from login-mode "
      "experiments only (one run per game).\n")


def report_table(results, w):
    w("| experiment | variant | n | frame ms (diff, %) | 95% CI ms | main CPU ms (diff) | process CPU ms (diff) | "
      "p99 ms (diff) | load ms (diff) | verdict (frame) |\n")
    w("|---|---|---|---|---|---|---|---|---|---|\n")
    for res in results:
        for i, v in enumerate(res["variants"]):
            a = v["m"].get("avg_ms", {})
            if i == 0:
                w("| %s | %s (ref) | %d | %.3f |  | %s | %s | %s | %s |  |\n" % (
                    res["experiment"], v["short"], v["n"], a.get("median", 0),
                    "%.3f" % v["m"]["main_cpu_ms"]["median"] if "main_cpu_ms" in v["m"] else "",
                    "%.3f" % v["m"]["proc_cpu_ms"]["median"] if "proc_cpu_ms" in v["m"] else "",
                    "%.2f" % v["m"]["p99_ms"]["median"] if "p99_ms" in v["m"] else "",
                    "%.0f" % v["m"]["load_ms"]["median"] if "load_ms" in v["m"] else ""))
                continue

            def d(key, prec):
                m = v["m"].get(key)
                if not m or "diff" not in m:
                    return ""
                return "%+.*f" % (prec, m["diff"])

            ci = a.get("ci")
            w("| %s | %s | %d | %s (%+.2f%%) | %s | %s | %s | %s | %s | %s |\n" % (
                res["experiment"], v["short"], v["n"], d("avg_ms", 3), a.get("pct", 0.0),
                "%+.3f .. %+.3f" % ci if ci else "", d("main_cpu_ms", 3), d("proc_cpu_ms", 3), d("p99_ms", 2),
                d("load_ms", 0), verdict(a) if a else "n/a"))
    w("\nRows per experiment:\n\n")
    for res in results:
        dr = ", ".join("%s %d" % kv for kv in sorted(res["dropped"].items())) or "none"
        drift = " Drift of base over the experiment: %+.2f%%." % res["drift_pct"] if "drift_pct" in res else ""
        wu = ""
        if res["mode"] == "session":
            wu = " Warm-up: %d run(s) a game%s%s." % (
                res.get("warmup_runs", 1), " (warmup_s %g)" % res["warmup_s"] if res.get("warmup_s") else "",
                ", order from game to game: %s" % res["game_order"] if res.get("game_order") else "")
        w("- **%s** (%s): %d rows, left out: %s.%s%s\n" % (res["name"], res["mode"], res["rows"], dr, drift, wu))
        pe = res.get("position") or {}
        if "early_pct" in pe:
            d = pe["late_pct"] - pe["early_pct"]
            w("  - position in the game: late runs %+.2f%% against early ones (%+.3f%% a run, %d runs)%s\n" % (
                d, pe.get("slope_pct_per_run", 0.0), pe["n"],
                " **WARNING: the frame time drifts inside a game: a longer warm-up, or a different order "
                "from game to game, before trusting differences of this size**" if abs(d) >= 1.0 else ""))
        if pe.get("warmup_pct"):
            w("  - warm-up runs against the plateau: %s\n" % ", ".join(
                "run %s %+.1f%%" % kv for kv in pe["warmup_pct"].items()))
        prof = res.get("profiles")
        if prof:
            if len(prof) == 1:
                w("  - addon profile: %s (every game)\n" % next(iter(prof)))
            else:
                w("  - **WARNING: games with different addon profiles**: %s\n" % ", ".join(
                    "%s %d runs" % kv for kv in sorted(prof.items())))
        for v in res["variants"]:
            w("  - `%s`: %d runs, frame %s%s\n" % (
                v["explicit"] or "base", v["n"],
                "%.3f ms (sd %.3f)" % (v["m"]["avg_ms"]["median"], v["m"]["avg_ms"]["sd"]) if "avg_ms" in v["m"] else "n/a",
                ", mean place in the game %.1f" % v["pos"] if "pos" in v and len(res["variants"]) > 1 else ""))
    w("\n")


def report_nights(res, w):
    ns = res.get("nights") or []
    w("Reference segment **%s**, night by night (base, the same tag every night):\n\n" % res["name"])
    if len(ns) < 2:
        w("Only this night so far: nothing to compare yet.\n\n")
    last = ns[-1] if ns else None
    w("| night | runs | frame ms | against the last night | main CPU ms | DLL |\n|---|---|---|---|---|---|\n")
    for n in ns:
        w("| %s | %d | %.3f | %s | %s | %s |\n" % (
            n["night"], n["n"], n["avg_ms"],
            "%+.2f%%" % (100.0 * (n["avg_ms"] / last["avg_ms"] - 1)) if n is not last else "",
            "%.3f" % n["main_cpu_ms"] if n.get("main_cpu_ms") is not None else "", ", ".join(n["versions"])))
    w("\n")


def load_experiments(d):
    """The variants_*.json files, in the campaign's order (segments as in the campaign file)."""
    exps = []
    for f in glob.glob(os.path.join(d, "variants_*.json")):
        with open(f, encoding="utf-8-sig") as fh:
            e = json.load(fh)
        for k in ("short", "explicit"):
            if isinstance(e[k], str):
                e[k] = [e[k]]
        exps.append(e)
    exps.sort(key=lambda e: (e.get("order", 1 << 30), e["name"]))
    return exps


def rows_of(tag, rows):
    return [r for r in rows if (r.get("tag") or "") == tag or (r.get("tag") or "").startswith(tag + "#")]


def analyse_all(exps, rows, since="", games=None):
    results = []
    for e in exps:
        every = rows_of(e["name"], rows)
        mine = [r for r in every if not since or (r.get("date") or "") >= since]
        if mine:
            res = analyse(e, mine, games)
            if e.get("reference"):
                res["nights"] = nights(e, every)
            results.append(res)
    return results


def load_games(d):
    """campaign_<name>\\games.csv (bench-campaign.ps1): one line a game, with its addon profile."""
    p = os.path.join(d, "games.csv")
    if not os.path.exists(p):
        return []
    with open(p, newline="", encoding="utf-8-sig") as fh:
        out = list(csv.DictReader(fh))
    for g in out:
        try:  # the last row can come a little after the game's end is noted
            t = datetime.datetime.strptime(g["end"], "%Y-%m-%d %H:%M:%S") + datetime.timedelta(seconds=30)
            g["end_slack"] = t.strftime("%Y-%m-%d %H:%M:%S")
        except (KeyError, TypeError, ValueError):
            pass
    return out


def load_since(d):
    """state.json's "_since": the campaign's first start (the rows before it are other nights')."""
    p = os.path.join(d, "state.json")
    if not os.path.exists(p):
        return ""
    with open(p, encoding="utf-8-sig") as fh:
        return json.load(fh).get("_since") or ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True, help="the campaign folder (Replays\\Results\\campaign_<name>)")
    ap.add_argument("--csv", help="bench_runs.csv (default: the campaign folder's parent)")
    ap.add_argument("--out", help="report file (default: <dir>\\report.md)")
    a = ap.parse_args()
    csv_path = a.csv or os.path.join(os.path.dirname(os.path.abspath(a.dir)), "bench_runs.csv")
    out_path = a.out or os.path.join(a.dir, "report.md")
    exps = load_experiments(a.dir)
    if not exps:
        sys.exit("no variants_*.json in %s" % a.dir)
    with open(csv_path, newline="", encoding="utf-8-sig") as fh:
        rows = list(csv.DictReader(fh))
    games = load_games(a.dir)
    results = analyse_all(exps, rows, load_since(a.dir), games)
    with open(out_path, "w", encoding="utf-8") as fh:
        report(results, fh, games)
    with open(os.path.splitext(out_path)[0] + ".json", "w", encoding="utf-8") as fh:
        json.dump(results, fh, indent=1)
    print("%d experiment(s) with results; report %s" % (len(results), out_path))


if __name__ == "__main__":
    main()
