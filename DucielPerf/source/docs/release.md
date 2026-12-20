# Making a release

The action **Make a release** (`.forgejo/workflows/release.yml`) builds
`ducielperf.dll` from a commit of `main`, tags that commit and publishes the release
with its notes and the DLL; the copy to octowow follows. It only starts by hand.

## Before

In a pull request merged into `main` (example: 1.2):

1. The version, `1.2` (tag `v1.2`) or `1.0.1` (tag `v1.0.1`), the same in these files:
   - `src/core/core.h`: `#define DP_VERSION "1.2"`
   - `assets/addons/DucielPerf/DucielPerf.toc`: `## Version: 1.2`
   - `assets/addons/DucielReplay/DucielReplay.toc`: `## Version: 1.2`
2. `CHANGELOG.md`: the first section is named `## 1.2 (2026-12-20)` (it was
   `## Unreleased (...)`). It becomes the release's notes.
3. Optional: `docs/releases/v1.2.md`, shorter notes for players, used instead of the
   changelog section.
4. `README.md`: *What's new* and the link to the release (a missing link is only a warning).

Then, on Windows, at that commit: `tests/run_tests.sh`, and the in-game checks. The
runner cannot do these (see [Tests](#tests)).

## Start it

On the repository's *Actions* page (*Make a release*, *Run workflow*, branch `main`),
or with the API:

```
POST https://git.duciel.dev/api/v1/repos/duciel/DucielPerf/actions/workflows/release.yml/dispatches
{"ref": "main", "inputs": {"version": "1.2", "mode": "dry-run"}, "return_run_info": true}
```

| Input | |
|---|---|
| `version` | `1.2` or `1.0.1`, without `v` |
| `mode` | `dry-run` (default): everything is checked and built, nothing is created. `draft`: a draft release with its DLL, no tag and no copy. `publish`: tag, public release, copy to octowow |
| `commit` | Commit of `main` to release; empty = its last commit |

Do a `dry-run` first: the notes, the DLL's size and its SHA-256 are in its log. Then
the same call with `"mode": "publish"`.

Publishing a draft on the *Releases* page creates the tag on the commit chosen and
starts the copy to octowow.

## What it does

1. Refuses, before creating anything, a malformed version, another version in the
   source or the changelog, a tag, release or draft that exists, a commit that is not
   on `main`, or a start from another branch (the last two are warnings in `dry-run`,
   to try a change of the action from its branch).
2. Downloads Zig 0.16.0 for Linux (checked against its SHA-256) and builds the DLL
   with `build.sh`, in a clean checkout of the commit.
3. Runs the tests that need no Windows.
4. Creates the release as a draft, attaches the DLL, then publishes it. Forgejo creates
   the tag at that moment, on the commit built: the release appears with its file, or not at all.
5. The publication starts the action *Copy release to octowow*, once (a dry run or a draft
   does not). Its result is separate: look at it too.

If the copy alone fails, the release is out: only the copy has to be started again (below).

## The same DLL on Windows

A build on the runner can be repeated: the same commit gives the same file, byte for
byte. A Windows build of that commit differs from it by 4 bytes out of 2 million, so by
its SHA-256 too. They are the last bits of two long double limits in the `hypot` of
Zig's own library, which Zig works out while compiling, less exactly on Windows than on
Linux. DucielPerf's code and data are identical. This holds if:

- Zig is the same version (`ZIG_VERSION` and `ZIG_SHA256` in `release.yml`, `tools/zig` on the PC);
- the files have LF line endings, as in git. With `core.autocrlf=true` the embedded
  addons get CRLF and the DLL is another one;
- the DLL's timestamp is the commit's date (`SOURCE_DATE_EPOCH`), not the time of the build.

To check a release's DLL from Git Bash:

```
git clone -c core.autocrlf=false https://git.duciel.dev/duciel/DucielPerf.git check && cd check
git checkout v1.2
PATH="/d/ducielperf/tools/zig:$PATH" SOURCE_DATE_EPOCH=$(git log -1 --format=%ct) ./build.sh
curl -sSfLO https://git.duciel.dev/duciel/DucielPerf/releases/download/v1.2/ducielperf.dll
cmp -l build/ducielperf.dll ducielperf.dll    # 4 lines
```

## Tests

`tests/run_tests.sh --native` is what the runner runs: the tests built for the machine
itself (ground shapes, icons, M2 patch, Lua pattern prefilter) and the addons' Lua
tests. All the others are 32-bit Windows programs, some of them need `WoW.exe`: run
`tests/run_tests.sh` on Windows before a release.

`node --test .forgejo/scripts/` tests the two scripts of the actions (Node 18).

## Copy to octowow

`.forgejo/workflows/copy-release.yml` copies the notes and files of a published release
to the mirror `Hapto/DucielPerf` on octowow.st. It runs when a release
is published or edited on git.duciel.dev, or by hand, for example after a failure:

```
POST https://git.duciel.dev/api/v1/repos/duciel/DucielPerf/actions/workflows/copy-release.yml/dispatches
{"ref": "main", "inputs": {"tag": "v1.2"}, "return_run_info": true}
```

Running it again is harmless: the release there is updated, and files already copied are left alone.

The tag has to reach octowow first, with the mirror's sync. The script asks for one every
minute, for 10 minutes, and logs each answer and the mirror's state (`mirror_updated`).
It fails at once when octowow refuses (HTTP 4xx: token, rights), otherwise at the end, saying
whether the mirror was updated meanwhile. octowow also syncs by itself every 8 hours:
once the tag is there, start the copy by hand.

For v1.1 (14 Dec 2026) both runs waited 10 minutes for nothing: the tag only came with
the periodic sync of 06:30 UTC, 7 hours later. For v1.0 and v1.0.1 the sync asked for
had worked within a second. The answers of octowow were not logged then, so why
it did nothing is not known.
