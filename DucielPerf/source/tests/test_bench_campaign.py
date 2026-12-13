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


def row(tag, variant, avg, run_in_proc, file="a.bin", start="100.0", date=None, **kw):
    r = {"date": date or "2026-12-04 01:00:%02d" % run_in_proc, "file": file, "avg_ms": "%.3f" % avg, "variant": variant,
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


def test_analyze_warmup():
    print("bench-analyze.py: warm-up, position in the game, nights")
    exp = {"name": "fm.ui", "experiment": "ui", "segment": "fm", "recording": "a.bin", "mode": "session",
           "short": ["base", "uimerge=0"], "explicit": ["uimerge=1", "uimerge=0"], "warmup_runs": 4}
    # two games, the frame time falling over the first 3 runs then flat; the order reversed in game 2
    rows = []
    for g, order in ((0, ["uimerge=1", "uimerge=0"]), (1, ["uimerge=0", "uimerge=1"])):
        for i in range(1, 8):
            v = order[(i - 1) % 2]
            avg = 10.0 + (0.5 if v == "uimerge=0" else 0) + max(0, 5 - i) * 0.5
            rows.append(row("fm.ui", v, avg, i, date="2026-12-0%d 01:00:%02d" % (5 + g, i)))
    res = ba.analyse(exp, rows)
    check("warmup_runs 4: 8 rows left out", res["dropped"].get("warm-up") == 8 and [v["n"] for v in res["variants"]] == [3, 3])
    check("plateau: the difference without the warm-up", abs(res["variants"][1]["m"]["avg_ms"]["diff"] - 0.5) < 0.01)
    pe = res["position"]
    check("no position effect left, warm-up runs above the plateau",
          abs(pe["late_pct"] - pe["early_pct"]) < 0.1 and pe["warmup_pct"]["1"] > 15)
    one = dict(exp, warmup_runs=1)
    pe1 = ba.analyse(one, rows)["position"]
    check("1 warm-up run: the drift inside a game is seen", pe1["late_pct"] - pe1["early_pct"] < -1.0)
    import io
    out = io.StringIO()
    ba.report([ba.analyse(one, rows)], out)
    check("report: the drift flagged", "WARNING: the frame time drifts inside a game" in out.getvalue())
    # a reference segment (one variant) night by night
    ref = {"name": "ref.base", "experiment": "base", "segment": "ref", "recording": "a.bin", "mode": "session",
           "short": ["base"], "explicit": [""], "warmup_runs": 1, "reference": True}
    rrows = [row("ref.base", "", 10.0 + (0.2 if d == 6 else 0), i, date="2026-12-%02d 02:00:%02d" % (d, i))
             for d in (6, 10) for i in range(1, 5)]
    rres = ba.analyse_all([ref], rrows, since="2026-12-10 00:00:00")
    check("reference: this night's rows only, the nights from all", rres[0]["variants"][0]["n"] == 3 and
          [n["night"] for n in rres[0]["nights"]] == ["2026-12-05", "2026-12-09"])
    out = io.StringIO()
    ba.report(rres, out)
    check("report: the reference night by night", "night by night" in out.getvalue() and "| 2026-12-05 | 3 | 10.200 | +2.00% |" in out.getvalue())
    games = [{"tag": "ref.base", "start": "2026-12-10 01:59:00", "end": "2026-12-10 02:00:04", "profile": "abc"}]
    check("addon profile of each row from games.csv", ba.analyse(ref, rrows[4:], games)["profiles"] == {"abc": 3})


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
        return [l.rstrip(chr(13) + chr(10)).split("|", 4) for l in fh if l.strip()]


def state(game, name):
    with open(os.path.join(game, "Replays", "Results", "campaign_" + name, "state.json"), encoding="utf-8-sig") as fh:
        return {k: v["status"] for k, v in json.load(fh).items() if not k.startswith("_")}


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
              [x for x in c if x[0] == "nef.render"][0][2:4] == ["5", "1"])
        check("login games: one run each, netplay_session=0",
              all(x[2:4] == ["1", "0"] for x in c if x[0] == "nef.threads") and order.count("nef.threads") == 3)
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


def make_addons(game, beta="disabled"):
    for name, ver in (("Alpha", "1.0"), ("Beta", "2.0"), ("Gamma", "")):
        d = os.path.join(game, "Interface", "AddOns", name)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name + ".toc"), "w") as fh:
            fh.write("## Interface: 11200\n" + ("## Version: %s\n" % ver if ver else "") + "a.lua\n")
        with open(os.path.join(d, "a.lua"), "w") as fh:
            fh.write("-- %s\n" % name)
    ch = os.path.join(game, "WTF", "Account", "ACC", "Realm", "Char")
    os.makedirs(ch, exist_ok=True)
    with open(os.path.join(ch, "AddOns.txt"), "w") as fh:
        fh.write("Alpha: enabled\nBeta: %s\n" % beta)
    return os.path.join(ch, "AddOns.txt")


def settle():
    """The fake game dates its rows 1, 2, 3... s ahead: wait until they are in the past before
    another campaign in the same folder (which counts the rows from its own start)."""
    import time
    time.sleep(9)


def log_of(game, name):
    with open(os.path.join(game, "Replays", "Results", "campaign_" + name, "campaign.log"), encoding="utf-8") as fh:
        return fh.read()


def test_campaign_order(ps):
    print("bench-campaign.ps1: warm-up, order from game to game, rows since the start, reference, addons")
    tmp = tempfile.mkdtemp(prefix="dp_campaign2_")
    try:
        game = make_game(tmp)
        camp = {"name": "wo", "run_s": 100, "cfg": {"framestats": 1}, "warmup_s": 250,
                "segments": [
                    {"name": "ref", "recording": "zg.bin", "fight": 1, "reference": True,
                     "experiments": [{"name": "base", "mode": "session", "runs": 2, "sessions": 1, "variants": ["base"]}]},
                    {"name": "ony", "recording": "ony.bin", "fight": 2,
                     "experiments": [{"name": "ui", "mode": "session", "runs": 4, "sessions": 2,
                                      "variants": ["base", "uimerge=0"]}]}]}
        p = run_campaign(ps, game, camp, "-DryRun")
        check("dry run: warm-up from warmup_s and run_s (250 s / 100 s: 3 runs)",
              p.returncode == 0 and "warm-up 3 run(s) a game (warmup_s 250); a run every 100 s (run_s); order rotate" in p.stdout)
        p = run_campaign(ps, game, camp)
        c = [x for x in calls(game) if x[0] == "ony.ui"]
        check("session game: runs + 3 warm-up runs", p.returncode == 0 and [x[2] for x in c] == ["7", "7"])
        check("order: game 2 rotated",
              [x[4] for x in c] == ["variants: uimerge=1 | uimerge=0", "variants: uimerge=0 | uimerge=1"])
        r = [x for x in calls(game) if x[0] == "ref.base"]
        check("one variant: no variants line, warm-up from warmup_s", [x[2:] for x in r] == [["5", "1", ""]])
        d = os.path.join(game, "Replays", "Results", "campaign_wo")
        rep = open(os.path.join(d, "report.md"), encoding="utf-8").read()
        check("report: warm-up rows left out, the variant's difference",
              "left out: warm-up 6." in rep and re.search(r"\| ui \| uimerge=0 \| 4 \| \+0\.(19|20)", rep) is not None)
        check("report: the reference segment", "Reference segment **ref.base**, night by night" in rep)
        st = json.load(open(os.path.join(d, "state.json"), encoding="utf-8-sig"))
        check("state: the campaign's start", re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d$", st.get("_since", "")) is not None)
        with open(os.path.join(d, "games.csv"), encoding="utf-8-sig") as fh:
            gl = list(csv.DictReader(fh))
        check("games.csv: a line a game, its order", [g["order"] for g in gl if g["tag"] == "ony.ui"] == ["0 1", "1 0"])

        # the same segment and experiment names, another campaign: tonight's rows only;
        # warmup_runs (experiment) over warmup_s (campaign); the run spacing from earlier rows
        camp2 = dict(camp, name="wo2", segments=[dict(camp["segments"][1])])
        camp2["segments"][0]["experiments"] = [dict(camp["segments"][1]["experiments"][0], warmup_runs=2)]
        n = len(calls(game))
        settle()
        p = run_campaign(ps, game, camp2)
        c2 = calls(game)[n:]
        check("earlier nights' rows do not count: 2 games again, 4 + 2 runs",
              p.returncode == 0 and [x[2] for x in c2] == ["6", "6"])
        rep2 = open(os.path.join(game, "Replays", "Results", "campaign_wo2", "report.md"), encoding="utf-8").read()
        check("report: this campaign's rows only", "| ui | uimerge=0 | 4 |" in rep2)
        camp3 = dict(camp2, name="wo3", warmup_s=5)
        camp3["segments"] = [dict(camp2["segments"][0], experiments=[dict(camp["segments"][1]["experiments"][0])])]
        p = run_campaign(ps, game, camp3, "-DryRun")
        check("run spacing from earlier rows (the fake game: 1 s)",
              re.search(r"warm-up 5 run\(s\) a game \(warmup_s 5\); a run every 1 s \(\d+ earlier runs\)", p.stdout) is not None)

        # logged out at each world entry: the whole campaign pauses, then the same experiment
        g3 = make_game(os.path.join(tmp, "c"))
        with open(os.path.join(g3, "fake_scenario.json"), "w") as fh:
            json.dump({"ony.ui": {"kick": 2}, "zg.outdoor": {"kick": 9}}, fh)
        kc = {"name": "kick", "run_s": 100, "cfg": {"framestats": 1}, "kick_pause_min": [30, 60],
              "segments": [
                  {"name": "ony", "recording": "ony.bin", "fight": 2,
                   "experiments": [{"name": "ui", "mode": "session", "runs": 2, "sessions": 1, "variants": ["base", "uimerge=0"]}]},
                  {"name": "zg", "recording": "zg.bin", "fight": 1,
                   "experiments": [{"name": "outdoor", "mode": "session", "runs": 2, "sessions": 1,
                                    "variants": ["base", "chunkcull=0"]}]}]}
        p = run_campaign(ps, g3, kc, "-MaxFailures", "1")
        order = [x[0] for x in calls(g3)]
        lg = log_of(g3, "kick")
        check("kicked: pauses (30, 60 min), the same experiment again, done",
              order[:3] == ["ony.ui"] * 3 and "the whole campaign pauses 30 min (pause 1 of 2), then ony.ui again" in lg
              and "pauses 60 min (pause 2 of 2), then ony.ui again" in lg and state(g3, "kick")["ony.ui"] == "done")
        check("kicks after the last pause: a failure of the experiment's own",
              order[3:6] == ["zg.outdoor"] * 3 and "KICKED again after 2 pause(s): counted as a failed game of zg.outdoor" in lg
              and state(g3, "kick")["zg.outdoor"] == "skipped")
        rep = open(os.path.join(g3, "Replays", "Results", "campaign_kick", "report.md"), encoding="utf-8").read()
        check("report: the kicked games and the pauses",
              "**Logged out to the character screen at each world entry**: 5 game(s)" in rep and "paused 4 time(s), 180 min" in rep)

        # the addon profile
        g2 = make_game(os.path.join(tmp, "b"))
        txt = make_addons(g2)
        prof = os.path.join(tmp, "profile.json")
        base = {"name": "ad", "run_s": 100, "cfg": {"framestats": 1},
                "addons": {"character": "ACC/Realm/Char", "reference": prof},
                "segments": [{"name": "ony", "recording": "ony.bin", "fight": 2,
                              "experiments": [{"name": "ui", "mode": "session", "runs": 2, "sessions": 1,
                                               "variants": ["base", "uimerge=0"]}]}]}
        p = run_campaign(ps, g2, base, "-SaveAddonProfile", prof)
        pj = json.load(open(prof, encoding="utf-8-sig"))
        check("-SaveAddonProfile: the loaded addons (not the disabled one), versions",
              p.returncode == 0 and sorted(pj["addons"]) == ["Alpha", "Gamma"] and pj["addons"]["Alpha"]["version"] == "1.0"
              and re.match(r"[0-9a-f]{10}$", pj["fingerprint"]) is not None)
        p = run_campaign(ps, g2, base)
        gl = list(csv.DictReader(open(os.path.join(g2, "Replays", "Results", "campaign_ad", "games.csv"), encoding="utf-8-sig")))
        rep = open(os.path.join(g2, "Replays", "Results", "campaign_ad", "report.md"), encoding="utf-8").read()
        check("profile as the reference: the game runs, its fingerprint in games.csv and the report",
              p.returncode == 0 and len(calls(g2)) == 1 and gl[0]["profile"] == pj["fingerprint"]
              and "addon profile: %s (every game)" % pj["fingerprint"] in rep)
        with open(os.path.join(g2, "Interface", "AddOns", "Alpha", "a.lua"), "a") as fh:
            fh.write("x = 1\n")
        p = run_campaign(ps, g2, dict(base, name="ad2"), fails=True)
        check("code changed: refused, no game, exit 2",
              p.returncode == 2 and len(calls(g2)) == 1 and "Alpha: code changed" in log_of(g2, "ad2"))
        settle()
        p = run_campaign(ps, g2, dict(base, name="ad3", addons=dict(base["addons"], on_mismatch="warn")))
        check("on_mismatch warn: logged, the games run",
              p.returncode == 0 and len(calls(g2)) == 2 and "WARNING: before the night" in log_of(g2, "ad3"))
        ref_txt = os.path.join(tmp, "ref-AddOns.txt")
        with open(ref_txt, "w") as fh:
            fh.write("Alpha: enabled\nBeta: enabled\n")
        p = run_campaign(ps, g2, dict(base, name="ad4", addons=dict(base["addons"], reference=ref_txt)), "-DryRun")
        check("an AddOns.txt as the reference: which addons are enabled",
              "Beta: loaded in the reference, not now" in p.stdout)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    test_analyze()
    test_analyze_warmup()
    ps = powershell()
    if ps:
        test_campaign(ps)
        test_campaign_order(ps)
    else:
        print("bench-campaign.ps1: no PowerShell, skipped")
    print("test_bench_campaign: " + ("all passed" if not failures else "%d FAILED" % failures))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
