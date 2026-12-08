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

Rows left out, with the reason counted in the report:
  warm-up     the first run of each game (session mode) or of the experiment (login mode)
  variant     variant_ok=0: the DLL could not set the variant live
  lua hook    script profiling on (scriptProfile 1): ~40% more script time
  background  the game window was not in front in some frames
  cursor      the mouse moved during the window
  busy        other programs used >= 5% of the cores during the window
  other recording / other window
              the row's file or window start is not the segment's (an older DLL
              reads a time window as the first marked fight)
"""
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


def label_of(row, mode):
    if mode == "login":
        tag = row.get("tag") or ""
        return tag.split("#", 1)[1] if "#" in tag else ""
    return row.get("variant") or ""


def analyse(exp, rows):
    mode = exp["mode"]
    explicit = exp["explicit"]
    short = exp["short"]
    rows = sorted(rows, key=lambda r: r["date"])
    dropped = {}

    def drop(why):
        dropped[why] = dropped.get(why, 0) + 1

    kept = []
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
        if mode == "session" and r.get("run_in_proc") == "1":
            drop("warm-up")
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
        lab = label_of(r, mode)
        if lab in explicit:
            groups[explicit.index(lab)].append(r)
        else:
            unknown += 1
    if unknown:
        dropped["other label"] = unknown

    metrics = list(METRICS) + ([LOAD] if mode == "login" else [])
    out = {"name": exp["name"], "experiment": exp.get("experiment") or exp["name"], "segment": exp.get("segment") or "",
           "recording": rec or "", "window": exp.get("window") or "", "note": exp.get("note") or "", "mode": mode,
           "rows": len(rows), "dropped": dropped, "variants": []}
    ref = groups[0]
    for i in range(len(explicit)):
        g = groups[i]
        v = {"short": short[i] if i < len(short) else explicit[i], "explicit": explicit[i], "n": len(g), "m": {}}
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


def report(results, out):
    w = out.write
    w("# Benchmark campaign report\n\n")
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
        w("- **%s** (%s): %d rows, left out: %s.%s\n" % (res["name"], res["mode"], res["rows"], dr, drift))
        for v in res["variants"]:
            w("  - `%s`: %d runs, frame %s\n" % (
                v["explicit"], v["n"],
                "%.3f ms (sd %.3f)" % (v["m"]["avg_ms"]["median"], v["m"]["avg_ms"]["sd"]) if "avg_ms" in v["m"] else "n/a"))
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


def analyse_all(exps, rows):
    results = []
    for e in exps:
        mine = rows_of(e["name"], rows)
        if mine:
            results.append(analyse(e, mine))
    return results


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
    results = analyse_all(exps, rows)
    with open(out_path, "w", encoding="utf-8") as fh:
        report(results, fh)
    with open(os.path.splitext(out_path)[0] + ".json", "w", encoding="utf-8") as fh:
        json.dump(results, fh, indent=1)
    print("%d experiment(s) with results; report %s" % (len(results), out_path))


if __name__ == "__main__":
    main()
