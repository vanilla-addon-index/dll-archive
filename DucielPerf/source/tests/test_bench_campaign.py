#!/usr/bin/env python3
"""Tests for the benchmark campaign tools (tools/bench-campaign.ps1, tools/bench-analyze.py).

    python tests/test_bench_campaign.py

bench-analyze.py is tested directly. bench-campaign.ps1 runs whole campaigns in a temporary
game folder with tests/bench_fake_game.ps1 standing in for the game (-FakeGame: no game is
started or killed, nothing outside the temporary folder is touched): segments and their
bench.txt lines, the interleaved order, resume from the rows, failed and refused games, the
cfg and bench.txt put back, the report per segment. Skipped where PowerShell is missing.
"""
import csv
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ next to tools/bench-analyze.py

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CAMPAIGN = os.path.join(ROOT, "tools", "bench-campaign.ps1")
FAKE = os.path.join(ROOT, "tests", "bench_fake_game.ps1")

failures = 0


def check(what, ok):
    global failures
    print("  %-64s %s" % (what, "ok" if ok else "FAIL"))
    if not ok:
        failures += 1


spec = importlib.util.spec_from_file_location("bench_analyze", os.path.join(ROOT, "tools", "bench-analyze.py"))
ba = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ba)


def row(tag, variant, avg, run_in_proc, file="a.bin", start="100.0", **kw):
    r = {"date": "2026-12-04 01:00:%02d" % run_in_proc, "file": file, "avg_ms": "%.3f" % avg, "variant": variant,
         "tag": tag, "run_in_proc": str(run_in_proc), "variant_ok": "1", "main_cpu_ms": "%.3f" % (avg * 0.7),
         "proc_cpu_ms": "%.3f" % (avg * 0.9), "p99_ms": "18", "gc_ms": "0.1", "other_cpu_pct": "0.5",
         "bg_frames": "0", "cursor_fixes": "0", "lua_hook": "0", "window_start_s": start}
    r.update(kw)
    return r


def test_analyze():
    print("bench-analyze.py")
    exp = {"name": "nef.render", "experiment": "render", "segment": "nef", "recording": "a.bin", "window": "fight 10",
           "mode": "session", "short": ["base", "fxcache=1"], "explicit": ["fxcache=0", "fxcache=1"]}
    rows = [row("nef.render", "fxcache=0", 10.0, 1)]
    for i in range(2, 10):
        v = "fxcache=1" if i % 2 else "fxcache=0"
        rows.append(row("nef.render", v, 10.0 + (0.3 if v == "fxcache=1" else 0) + i * 0.001, i))
    rows.append(row("nef.render", "fxcache=1", 99.0, 11, file="other.bin"))
    res = ba.analyse(exp, rows)
    check("warm-up and other recording left out",
          res["dropped"].get("warm-up") == 1 and res["dropped"].get("other recording") == 1)
    check("groups by variant", [v["n"] for v in res["variants"]] == [4, 4])
    d = res["variants"][1]["m"]["avg_ms"]
    check("variant slower by ~0.3 ms, interval above 0", abs(d["diff"] - 0.3) < 0.01 and d["ci"][0] > 0)
    timed = dict(exp, name="ony.ui", experiment="ui", segment="ony", window="9:10-10:40 (90 s)", window_start_s=550)
    trows = [row("ony.ui", "fxcache=0", 10, 2, start="550.0"), row("ony.ui", "fxcache=1", 10, 3, start="550.0"),
             row("ony.ui", "fxcache=1", 10, 4, start="0.0"), row("ony.ui", "fxcache=1", 10, 5, start="")]
    tres = ba.analyse(timed, trows)
    check("timed segment: rows of another window left out", tres["dropped"].get("other window") == 2)
    login = {"name": "nef.threads", "experiment": "threads", "segment": "nef", "recording": "a.bin", "mode": "login",
             "short": ["base", "m2anim_threads=0"], "explicit": ["m2anim_threads=3", "m2anim_threads=0"]}
    lrows = [row("nef.threads#m2anim_threads=3", "", 10, 1)] + [
        row("nef.threads#m2anim_threads=%d" % (3 if i % 2 else 0), "", 10 + (0 if i % 2 else 0.5), 1) for i in range(6)]
    lres = ba.analyse(login, lrows)
    check("login mode: label from the tag, first row warm-up",
          lres["dropped"].get("warm-up") == 1 and [v["n"] for v in lres["variants"]] == [3, 3])
    check("rows_of: tag and tag#variant, not a longer name",
          len(ba.rows_of("nef.threads", lrows + [row("nef.threads2", "", 1, 2)])) == 7)
    import io
    out = io.StringIO()
    ba.report([res, lres, tres], out)
    text = out.getvalue()
    check("report: one part per segment, in order",
          text.find("## nef: a.bin, fight 10") < text.find("## ony: a.bin, 9:10-10:40") and "## nef" in text)
    check("report: experiment names without the segment", "| render | fxcache=1 |" in text)
    out = io.StringIO()
    ba.report([dict(res, segment="")], out)
    check("one-recording campaign: no segment heading", "## " not in out.getvalue())


def powershell():
    for exe in ("powershell", "pwsh"):
        p = shutil.which(exe)
        if p:
            return p
    return None


CFG = "framestats=1\nfxcache=0\nm2anim_threads=3\nuimerge=1\nchunkcull=1\n"


def make_game(tmp):
    game = os.path.join(tmp, "game")
    os.makedirs(os.path.join(game, "Replays", "Results"))
    os.makedirs(os.path.join(game, "Logs"))
    for name in ("bwl.bin", "zg.bin", "ony.bin"):
        with open(os.path.join(game, "Replays", name), "wb") as fh:
            fh.write(b"x")
    with open(os.path.join(game, "ducielperf.cfg"), "w") as fh:
        fh.write(CFG)
    with open(os.path.join(game, "Replays", "bench.txt"), "w") as fh:
        fh.write("bwl.bin\n3\nluavm=0,1\n")
    with open(os.path.join(game, "dxvk.conf"), "w") as fh:
        fh.write("d3d9.presentInterval = 0\n")
    return game


def run_campaign(ps, game, camp, *extra, fails=False):
    path = os.path.join(game, "..", "campaign_%s.json" % camp["name"])
    with open(path, "w") as fh:
        json.dump(camp, fh)
    cmd = [ps, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", CAMPAIGN, "-Campaign", path, "-Game", game,
           "-FakeGame", FAKE, "-Hours", "1"] + list(extra)
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    if p.returncode != 0 and not fails:
        print(p.stdout[-3000:])
        print(p.stderr[-3000:])
    return p


def calls(game):
    p = os.path.join(game, "fake_calls.log")
    if not os.path.exists(p):
        return []
    with open(p, encoding="utf-8-sig") as fh:
        return [l.strip().split("|") for l in fh if l.strip()]


def state(game, name):
    with open(os.path.join(game, "Replays", "Results", "campaign_" + name, "state.json"), encoding="utf-8-sig") as fh:
        return {k: v["status"] for k, v in json.load(fh).items()}


def csv_rows(game):
    with open(os.path.join(game, "Replays", "Results", "bench_runs.csv"), newline="", encoding="utf-8-sig") as fh:
        return list(csv.DictReader(fh))


def night(name):
    return {
        "name": name, "run_s": 120, "login_run_s": 100, "stall_min": 8,
        "cfg": {"framestats": 1},
        "segments": [
            {"name": "nef", "recording": "bwl.bin", "fight": 10, "run_s": 205,
             "experiments": [
                 {"name": "render", "mode": "session", "runs": 4, "sessions": 2, "variants": ["base", "fxcache=1"]},
                 {"name": "threads", "mode": "login", "runs": 2, "variants": ["base", "m2anim_threads=0"]}]},
            {"name": "ony", "recording": "ony.bin", "start": "9:10", "end": "10:40", "note": "UI",
             "cfg": {"uimerge": 1},
             "experiments": [{"name": "ui", "mode": "session", "runs": 4, "sessions": 2, "variants": ["base", "uimerge=0"]}]},
            {"name": "zg", "recording": "zg.bin", "start": 1200, "length": 150,
             "experiments": [{"name": "outdoor", "mode": "session", "runs": 4, "sessions": 1,
                              "variants": ["base", "chunkcull=0"]}]},
        ],
    }


def test_campaign(ps):
    print("bench-campaign.ps1 (fake game)")
    tmp = tempfile.mkdtemp(prefix="dp_campaign_")
    try:
        game = make_game(tmp)
        # --- dry run: the plan, nothing written to the game's files
        p = run_campaign(ps, game, night("dry"), "-DryRun")
        check("dry run ok", p.returncode == 0)
        check("dry run: segments and windows in the plan",
              "segment ony: ony.bin, 9:10-10:40 (90 s) - UI" in p.stdout and "segment zg: zg.bin, 20:00-22:30" in p.stdout
              and "nef.render" in p.stdout)
        check("dry run: no game", not calls(game))

        # --- a night: ony's first game makes no row, zg's window refused by the DLL
        with open(os.path.join(game, "fake_scenario.json"), "w") as fh:
            json.dump({"ony.ui": {"fail": 1}, "zg.outdoor": {"setup": True}}, fh)
        p = run_campaign(ps, game, night("n2"))
        check("campaign ok", p.returncode == 0)
        c = calls(game)
        order = [x[0] for x in c]
        check("round 1 forward, round 2 backward (A B C, C B A)",
              order[:6] == ["nef.render"] + ["nef.threads"] * 3 + ["ony.ui", "zg.outdoor"] and
              order[6:9] == ["ony.ui", "nef.render", "ony.ui"])
        lines2 = {x[0]: x[1] for x in c}
        check("bench.txt line 2: fight 10 -> 9, @start-end, start+length",
              lines2["nef.render"] == "9" and lines2["ony.ui"] == "@550-640" and lines2["zg.outdoor"] == "@1200-1350")
        check("session games: runs + warm-up, netplay_session=1",
              [x for x in c if x[0] == "nef.render"][0][2:] == ["5", "1"])
        check("login games: one run each, netplay_session=0",
              all(x[2:] == ["1", "0"] for x in c if x[0] == "nef.threads") and order.count("nef.threads") == 3)
        st = state(game, "n2")
        check("state: done, done, done, skipped (refused window)",
              st == {"nef.render": "done", "nef.threads": "done", "ony.ui": "done", "zg.outdoor": "skipped"})
        check("ony: the failed game made again (3 games)", order.count("ony.ui") == 3)
        check("zg: one game only (refused at once)", order.count("zg.outdoor") == 1)
        rows = csv_rows(game)
        check("rows tagged per segment",
              len([r for r in rows if r["tag"] == "nef.render"]) == 10 and
              len([r for r in rows if r["tag"].startswith("nef.threads#")]) == 3 and
              len([r for r in rows if r["tag"] == "ony.ui"]) == 10)
        with open(os.path.join(game, "ducielperf.cfg")) as fh:
            check("ducielperf.cfg put back", fh.read() == CFG)
        with open(os.path.join(game, "Replays", "bench.txt")) as fh:
            check("bench.txt put back", fh.read() == "bwl.bin\n3\nluavm=0,1\n")
        d = os.path.join(game, "Replays", "Results", "campaign_n2")
        with open(os.path.join(d, "report.md"), encoding="utf-8") as fh:
            rep = fh.read()
        check("report: a part per segment", "## nef: bwl.bin, fight 10" in rep and "## ony: ony.bin, 9:10-10:40" in rep)
        check("report: the variant's difference", re.search(r"\| ui \| uimerge=0 \| 4 \| \+0\.(19|20)", rep) is not None)
        log = open(os.path.join(d, "campaign.log"), encoding="utf-8").read()
        check("log: the refused window", "the segment's window cannot be measured" in log)
        check("fail logs kept", any(f.startswith("fail_") for f in os.listdir(d)))

        # --- started again: nothing left to do
        n = len(calls(game))
        p = run_campaign(ps, game, night("n2"))
        check("resumed: nothing run again", p.returncode == 0 and len(calls(game)) == n)

        # --- resume from rows: a cut game's rows count; a kicked game is killed at once
        game2 = make_game(os.path.join(tmp, "b"))
        with open(os.path.join(game2, "fake_scenario.json"), "w") as fh:
            json.dump({"nef.render": {"partial": 3}, "ony.ui": {"kick": 1}}, fh)
        camp = night("cut")
        camp["order"] = "sequential"
        camp["segments"] = camp["segments"][:2]
        p = run_campaign(ps, game2, camp)
        c = calls(game2)
        order = [x[0] for x in c]
        check("sequential: each experiment to its end",
              order == ["nef.render"] * 3 + ["nef.threads"] * 3 + ["ony.ui"] * 3)
        check("a cut game's rows count: 2 + 4 + 2 measured",
              [x[2] for x in c if x[0] == "nef.render"] == ["5", "5", "3"])
        log = open(os.path.join(game2, "Replays", "Results", "campaign_cut", "campaign.log"), encoding="utf-8").read()
        check("kicked game recognised", "logged out to the character screen" in log)
        check("all done", set(state(game2, "cut").values()) == {"done"})

        # --- a login experiment over 2 turns: (4 + 1) / 2 -> 3 games, then 2
        game5 = make_game(os.path.join(tmp, "e"))
        camp = night("turns")
        camp["segments"] = camp["segments"][:2]
        camp["segments"][0]["experiments"][1]["runs"] = 4
        camp["segments"][0]["experiments"][1]["sessions"] = 2
        p = run_campaign(ps, game5, camp)
        order = [x[0] for x in calls(game5)]
        check("login over 2 turns, interleaved",
              order == ["nef.render"] + ["nef.threads"] * 3 + ["ony.ui"] * 2 + ["nef.threads"] * 2 + ["nef.render"])

        # --- an older DLL and a time window: the segment is skipped
        game3 = make_game(os.path.join(tmp, "c"))
        with open(os.path.join(game3, "fake_scenario.json"), "w") as fh:
            json.dump({"ony.ui": {"old_dll": True}}, fh)
        camp = night("old")
        camp["segments"] = camp["segments"][1:2]
        p = run_campaign(ps, game3, camp)
        log = open(os.path.join(game3, "Replays", "Results", "campaign_old", "campaign.log"), encoding="utf-8").read()
        check("old DLL with a time window: segment skipped",
              state(game3, "old") == {"ony.ui": "skipped"} and "does not know time windows" in log)

        # --- the first form (one recording): tags are the experiment names, -Only
        game4 = make_game(os.path.join(tmp, "d"))
        old = {"name": "v1", "recording": "bwl.bin", "fight": 4, "run_s": 130, "cfg": {"framestats": 1},
               "experiments": [{"name": "a", "mode": "session", "runs": 4, "sessions": 1, "variants": ["base", "fxcache=1"]},
                               {"name": "b", "mode": "session", "runs": 4, "sessions": 1, "variants": ["base", "uimerge=0"]}]}
        p = run_campaign(ps, game4, old, "-Only", "b")
        c = calls(game4)
        check("one-recording campaign file: tag = experiment, fight 4 -> 3, -Only",
              [x[:2] for x in c] == [["b", "3"]] and state(game4, "v1") == {"b": "done"})
        bad = dict(old, experiments=[{"name": "x", "mode": "session", "runs": 4, "variants": ["base", "nokey=1"]}])
        p = run_campaign(ps, game4, bad, "-DryRun", fails=True)
        check("a key without a value refused before the night", p.returncode != 0)
        bad = night("bad")
        bad["segments"][1]["fight"] = 2
        p = run_campaign(ps, game4, bad, "-DryRun", fails=True)
        check("a fight and a time window refused", p.returncode != 0)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    test_analyze()
    ps = powershell()
    if ps:
        test_campaign(ps)
    else:
        print("bench-campaign.ps1: no PowerShell, skipped")
    print("test_bench_campaign: " + ("all passed" if not failures else "%d FAILED" % failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
