# Bridge: addons and programs outside the game (design, 28 Nov 2026)

Status: **design only, nothing built.** Todo: P25 in docs/archive/ducielperf-prompts.md.
Wiki page (user side): wiki/External-programs.md.

## Goal

Let an addon exchange data with a program running beside the game, both ways,
close to real time:

- **out**: e.g. an EPGP addon's standings pushed to a Google Sheet without
  copy/paste, combat data to Chronicle;
- **in**: e.g. data fetched from a website shown in an addon without `/reload`.

## Decision: files, no network in the game

The game process never touches the network. Lua writes and reads a few local
files; a **companion program** outside the game does every network call.

```
addon --append--> CustomData\Bridge_<channel>.out   --> companion --> web / Google Sheet
addon <--read---- CustomData\Bridge_<channel>.in    <-- companion <-- web
addon <--read---- CustomData\Bridge_<channel>.ack   <-- companion (what it has sent)
```

Why not an HTTP function in Lua (even private, even with an allow list):

- **All Lua is one trust level.** Every addon and every pasted `/run` can call any
  global. The calling addon cannot be proven: `callerAddon()`
  (src/modules/models.cpp) reads the chunk name, which `loadstring(code,
  "@Interface\\AddOns\\X\\x.lua")` forges. And `DucielPerf_SetSetting` lets Lua
  change any setting, so an allow list must never be a setting.
- **Sending data out** is how data gets stolen: whispers, guild chat, names, IP. Even
  GET-only leaks through the query string.
- **Downloaded text run with `loadstring`** = whoever controls the server runs Lua
  in every client.
- **Freezes and GC spikes** from blocking calls or large responses.
- **Antivirus**: an injected DLL that opens connections looks like malware.

With files, the worst a rogue addon can do is write junk into a local file. The
companion checks the format and holds the URLs and secrets, which Lua never sees.

## Finding: the in-game half already exists (nampower)

`nampower.dll` (in the OctoWoW folder) gives Lua three functions over the
`<WoW>\CustomData\` folder:

| Function | Use |
|---|---|
| `WriteCustomFile(name, text, mode)` | `mode` `"a"` appends, `"w"` overwrites; returns false on failure |
| `ReadCustomFile(name)` | whole file as a string, `nil` if missing |
| `CustomFileExists(name)` | ChronicleCompanion reports it said "exists" for every file: use `ReadCustomFile` instead |

Already used by ChronicleCompanion (file.lua) and PerfLog. **Chronicle already
works this way**: ChronicleCompanion appends upload requests to
`CustomData\ChronicleRPC.requests`, and its separate app *Chronicle Sidekick*
(github.com/Emyrk/chronicle-sidekick) reads them, uploads, and writes
`ChronicleRPC.status`. The addon cannot name URLs, headers or tokens
(SIDEKICK_PROTOCOL.md, "RPC v1", one method `combat_log.upload`; new methods need
an agreed contract, Sidekick issue #32). Uploads are after the fact (`/chron
save`, then upload), not real time.

So **ducielperf adds nothing at first**: the bridge is a file convention on top
of nampower plus a companion. ducielperf only adds a function if one of the gaps
below is measured.

### To check in nampower before relying on it

- Name check: are `..`, `\`, `/`, `:` and drive letters refused? (the Chronicle
  doc says "no path separators"; not verified in the DLL).
- Size limits per write, per file, per folder (an addon could fill the disk).
- Cost on the main thread: one `WriteCustomFile(.., "a")` of 1 KB and one
  `ReadCustomFile` of 64 KB, timed with `/dperf ft` or scripttime.
- Does it keep the file open, flush on every write, and share it for reading
  (`FILE_SHARE_READ`) while the companion reads it?
- `ReadCustomFile` while the companion replaces the file (rename): error, old
  copy or new copy, never half a file?

## Convention

Channel names: `[a-z0-9_]`, at most 32 characters. One channel = one addon use
(`epgp`, `prices`...). Files in `CustomData\`:

| File | Written by | Read by | Content |
|---|---|---|---|
| `Bridge_<ch>.out` | addon (append) | companion | records to send |
| `Bridge_<ch>.ack` | companion (replace) | addon | last sequence number sent |
| `Bridge_<ch>.in` | companion (replace) | addon | data for the addon |
| `Bridge_status` | companion (replace) | addons | `ready` / `offline` / `sign_in_required`, time |

**One writer per file**: the addon never writes `.in`/`.ack`, the companion never
writes `.out`.

### Out records

One record per line: `<seq>\t<unix time>\t<payload>\n`. `seq` grows by 1 per
record, kept in the addon's SavedVariables. The payload is JSON or plain text with
`\\`, `\t`, `\n` escaped so a record is always exactly one line.

- The companion reads new lines, sends them, then writes `.ack` = the last `seq`
  sent.
- The addon empties `.out` (`"w"` with `""`) once `.ack` >= the last `seq`
  written, and then only. The companion tracks by `seq`, not file offset: if the
  file got shorter it reads from the start and skips `seq` <= ack.
- Nothing is lost if the companion is not running: records wait in `.out`.

### In data

The companion writes a temporary file and renames it over `Bridge_<ch>.in`
(`MoveFileEx` with `MOVEFILE_REPLACE_EXISTING`), so the addon never sees half a
file. First line: `v1\t<unix time>\t<seq>`; then one record per line, fields
tab-separated, same escaping. The addon polls (every 2-10 s, OnUpdate timer) and
re-parses only when the header `seq` changed.

**Never `loadstring`/`RunScript` the content**, even from your own companion:
it holds text that came from the web.

## Limits (addon side; the companion enforces them too)

- Record <= 4 KB, `.out` <= 1 MB (stop writing and warn when `.ack` is behind),
  `.in` <= 256 KB.
- At most a few writes per second per channel: batch in Lua, write on a timer.
- Anything in `CustomData\` can be read by every addon and every program on the
  PC (as SavedVariables already are): no passwords or tokens in it.

## Companion (separate private repo, later)

- Watches `CustomData\Bridge_*.out` (`ReadDirectoryChangesW` or polling), one
  handler per channel; writes `.ack`, `.in`, `Bridge_status`.
- Holds URLs and secrets in its own config under `%APPDATA%`, never in the game
  folder.
- Checks every record against the channel's format before sending; rejects and
  logs the rest.
- Started by the launcher (`Octowow.bat`) or at Windows login; tray icon or
  console.

Uses, each decided later:

- **Google Sheets (EPGP)**: an Apps Script web app (`doPost`) with a shared secret
  held by the companion, or the Sheets API with a service account. Undecided.
- **Chronicle**: Sidekick already uploads. Real time is not a requirement now; if
  it becomes one, it belongs in Sidekick's protocol (a new RPC method agreed with
  its author), not in a second uploader.

## What ducielperf could add later (only for a measured gap)

- A safer wrapper if nampower lacks name checks or size limits (`DP_Bridge*`, one
  folder, channel names only).
- Writes handed to a worker thread if `WriteCustomFile` costs >= 0.1 ms on the
  main thread.
- An event when `.in` changes (one directory watch in the DLL) instead of each
  addon polling.

## Open questions

- Is real time needed at all for the first uses, or is "send on logout / on
  demand" enough?
- Google Sheets: Apps Script or Sheets API.
- Companion language (Python, C#, Go) and how it starts.
