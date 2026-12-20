#!/usr/bin/env python3
"""Sums the allocation sections (setting allocstats, 1.0.1) of ducielperf_freezes.log.

    python tools/allocstats.py D:\\OctoWoW\\Logs\\ducielperf_freezes.log
    python tools/allocstats.py LOG [LOG...] [--since 2026-12-10] [--until 2026-12-11T06:00]
                               [--pid 1234] [--top 25] [--sessions]

Reads every freeze report that has an "allocations (allocstats ...)" section (reports
without one are counted apart) and prints, over all of them:
  - the freezes, their total time, and how many spent >= 30% of the frame allocating;
  - per path (vcommit, vreserve, vfree, heap, smem): calls, MB, ms and share of freeze time;
  - per module (WoW.exe, WoW.exe (Lua), each DLL): the same, by path;
  - the top call sites (module+offset, "via" = who called SMemAlloc);
  - with --sessions, one line per game process (pid).
The session dumps written by /dperf allocstats are skipped (their numbers are already in
the freeze reports). Paths nest (smem > heap > vcommit): never add their times up; the
"allocating" time of a freeze is its outermost records only. Each report lists only its 12
slowest sites, so the site totals are a lower bound; module totals are complete up to 10
modules per freeze. Standard library only.
"""
import argparse
import collections
import re
import sys

HEADER = re.compile(r"^=== (\d{4}-\d\d-\d\d) (\d\d:\d\d:\d\d)  frame (\d+) ms .*?pid (\d+)")
TITLE = re.compile(r"^allocations \(allocstats.*?(?:from (\d+) ms|not measured).*?: (\d+) page faults, commit ([-+][\d.]+) MB")
PATHS = ("vcommit", "vreserve", "vfree", "heap", "smem")
TRIPLE = re.compile(r"(\w+) (\d+)/(\d+) KB/([\d.]+) ms")
SITE = re.compile(r"^alloc site (\w+)((?:\+\w+)*) (.+?)(?: via (.+?))?: (\d+)/(\d+) KB/([\d.]+) ms$")


class Acc:
    __slots__ = ("calls", "kb", "ms")

    def __init__(self):
        self.calls = 0
        self.kb = 0.0
        self.ms = 0.0

    def add(self, calls, kb, ms):
        self.calls += calls
        self.kb += kb
        self.ms += ms


def triples(text):
    for m in TRIPLE.finditer(text):
        if m.group(1) in PATHS:
            yield m.group(1), int(m.group(2)), float(m.group(3)), float(m.group(4))


def parse(paths, args):
    """Yields one dict per freeze report: date, pid, frame_ms, title, total, modules, sites."""
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as f:
            cur = None
            for raw in f:
                line = raw.rstrip("\r\n")
                if line.startswith("=== "):
                    if cur:
                        yield cur
                    cur = None
                    m = HEADER.match(line)
                    # not a report (e.g. "allocation totals for this session"), or one written during a
                    # freeze (1.2): no allocations in it, and the frame's own report follows
                    if not m or "(still frozen" in line:
                        continue
                    stamp = m.group(1) + "T" + m.group(2)
                    if args.since and stamp < args.since:
                        continue
                    if args.until and stamp >= args.until:
                        continue
                    if args.pid and m.group(4) != args.pid:
                        continue
                    cur = {"stamp": stamp, "pid": m.group(4), "frame_ms": float(m.group(3)), "has": False,
                           "armed_ms": None, "faults": 0, "commit_mb": 0.0, "total": {}, "modules": {}, "sites": []}
                    continue
                if cur is None:
                    continue
                if line.startswith("allocations (allocstats"):
                    t = TITLE.match(line)
                    cur["has"] = True
                    if t:
                        cur["armed_ms"] = float(t.group(1)) if t.group(1) else None
                        cur["faults"] = int(t.group(2))
                        cur["commit_mb"] = float(t.group(3))
                elif line.startswith("alloc total: "):
                    cur["total"] = {p: (c, kb, ms) for p, c, kb, ms in triples(line)}
                elif line.startswith("alloc module "):
                    k = line.find(": ", len("alloc module "))  # module names have no ": "
                    name, rest = line[len("alloc module "):k], line[k + 2:]
                    cur["modules"][name] = {p: (c, kb, ms) for p, c, kb, ms in triples(rest)}
                elif line.startswith("alloc site "):
                    s = SITE.match(line)
                    if s:
                        cur["sites"].append((s.group(1), s.group(2), s.group(3), s.group(4) or "", int(s.group(5)),
                                             float(s.group(6)), float(s.group(7))))
            if cur:
                yield cur


def outer_ms(fr):
    """Time a freeze spent allocating: its outermost records (smem; heap not under smem;
    virtual memory calls under neither)."""
    t = 0.0
    for path, flags, _, _, _, _, ms in fr["sites"]:
        if path == "smem" and "+smem" not in flags:
            t += ms
        elif path == "heap" and "+smem" not in flags and "+heap" not in flags:
            t += ms
        elif path in ("vcommit", "vreserve", "vfree") and not flags:
            t += ms
    return t


def mb(kb):
    return kb / 1024.0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--since", help="first report time, e.g. 2026-12-10 or 2026-12-10T21:00")
    ap.add_argument("--until", help="reports before this time")
    ap.add_argument("--pid", help="one game process")
    ap.add_argument("--top", type=int, default=25, help="call sites shown (default 25)")
    ap.add_argument("--sessions", action="store_true", help="one line per game process")
    args = ap.parse_args()

    n_all = n = 0
    frame_ms = 0.0
    alloc_heavy = 0
    alloc_heavy_ms = 0.0
    faults = 0
    total = collections.defaultdict(Acc)
    mods = collections.defaultdict(lambda: collections.defaultdict(Acc))
    sites = collections.defaultdict(Acc)
    sess = collections.OrderedDict()
    for fr in parse(args.logs, args):
        n_all += 1
        if not fr["has"]:
            continue
        n += 1
        frame_ms += fr["frame_ms"]
        faults += fr["faults"]
        o = outer_ms(fr)
        if o >= 0.3 * fr["frame_ms"]:
            alloc_heavy += 1
            alloc_heavy_ms += fr["frame_ms"]
        for p, (c, kb, ms) in fr["total"].items():
            total[p].add(c, kb, ms)
        for name, d in fr["modules"].items():
            for p, (c, kb, ms) in d.items():
                mods[name][p].add(c, kb, ms)
        for path, flags, site, via, c, kb, ms in fr["sites"]:
            sites[(path + flags, site, via)].add(c, kb, ms)
        s = sess.setdefault(fr["pid"], {"first": fr["stamp"], "last": fr["stamp"], "n": 0, "ms": 0.0, "outer": 0.0,
                                        "paths": collections.defaultdict(Acc),
                                        "mods": collections.defaultdict(float)})
        s["last"] = fr["stamp"]
        s["n"] += 1
        s["ms"] += fr["frame_ms"]
        s["outer"] += o
        for p, (c, kb, ms) in fr["total"].items():
            s["paths"][p].add(c, kb, ms)
        for name, d in fr["modules"].items():
            s["mods"][name] += max((ms for _, _, ms in d.values()), default=0.0)

    print(f"{n_all} freeze reports, {n} with an allocation section (allocstats on), {frame_ms / 1000:.1f} s of frames")
    if not n:
        print("nothing to sum: switch allocstats on (/dperf allocstats on, with watchdog=1)")
        return 0
    outer_total = sum(s["outer"] for s in sess.values())
    print(f"time allocating (outermost calls): {outer_total / 1000:.2f} s = {100 * outer_total / frame_ms:.1f}% "
          f"of the freeze time; {alloc_heavy} freezes ({alloc_heavy_ms / 1000:.1f} s) spent >= 30% of the frame "
          f"allocating (top sites only, a lower bound)")
    print(f"page faults in the freezes: {faults} ({faults / n:.0f} per freeze)")
    print()
    print("By path (nested: smem > heap > vcommit, do not add the times):")
    print(f"  {'path':9} {'calls':>9} {'MB':>9} {'ms':>9} {'% of freeze time':>17}")
    for p in PATHS:
        a = total.get(p)
        if a and a.calls:
            print(f"  {p:9} {a.calls:9d} {mb(a.kb):9.1f} {a.ms:9.1f} {100 * a.ms / frame_ms:16.2f}%")
    print()
    print("By module (calls/MB/ms per path; sorted by the largest time):")
    order = sorted(mods.items(), key=lambda kv: -max(a.ms for a in kv[1].values()))
    for name, d in order:
        parts = [f"{p} {d[p].calls}/{mb(d[p].kb):.1f} MB/{d[p].ms:.1f} ms" for p in PATHS if p in d and d[p].calls]
        print(f"  {name:28} " + ", ".join(parts))
    print()
    print(f"Top {args.top} call sites by time (path+flags  site  [via caller of SMemAlloc]):")
    for (path, site, via), a in sorted(sites.items(), key=lambda kv: -kv[1].ms)[: args.top]:
        v = f"  via {via}" if via else ""
        print(f"  {a.ms:9.1f} ms {a.calls:8d} calls {mb(a.kb):8.1f} MB  {path:14} {site}{v}")
    if args.sessions:
        print()
        print("By session (game process):")
        for pid, s in sess.items():
            top = max(s["mods"].items(), key=lambda kv: kv[1])[0] if s["mods"] else "-"
            vc = s["paths"].get("vcommit")
            print(f"  pid {pid:>6}  {s['first']} .. {s['last'][11:]}  {s['n']:4d} freezes {s['ms'] / 1000:7.1f} s  "
                  f"allocating {s['outer'] / 1000:6.2f} s  vcommit {vc.ms if vc else 0:7.1f} ms  top module {top}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
