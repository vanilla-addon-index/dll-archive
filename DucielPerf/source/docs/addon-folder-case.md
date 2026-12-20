# Addon folders with the wrong case (setting addoncase, 1.2)

A player got this error again and again:

```
Interface\AddOns\pfquest\updatenotify.lua:37: attempt to compare nil with number
```

Their folder was `Interface\AddOns\pfquest`; the addon is `pfQuest`. Windows
opens the files either way, so the addon loads, but the client names an addon
after its folder as written on disk. pfQuest starts with
`if arg1 == "pfQuest"` on `ADDON_LOADED`: with "pfquest" that is never true,
its version stays nil and the first version message from another player fails.

Code: `src/core/addoncase.cpp`, rules in `src/core/addoncase_core.h`, test
`tests/test_addoncase.cpp`.

## 1. Where the name comes from (WoW.exe 5875)

| Address | What |
|---|---|
| 0x51C740 | `AddOns_Init`, at each account login: empties the list, calls the scan |
| 0x51C760 | `ScanAddOns`. First the files in the MPQs (callback 0x51C910), then the folders on disk: 0x51C780 pushes the callback 0x51D7B0, 0x51C78F calls 0x42AD10 |
| 0x42AD10 | `FindFirstFile` / `FindNextFile` loop. Fills a record on its stack (+4 attributes, +8 the name, 0x104 bytes) and calls the callback with it in ecx |
| 0x51D7B0 | The callback: a directory not starting with `.` goes to `AddOn_Register` |
| 0x51C9B0 | `AddOn_Register(ecx = name)`: returns if the name is known, reads `Interface\AddOns\<name>\<name>.toc`, copies the name **as given** to the entry's +0x14 |
| 0x51F240 | Loads an addon. At 0x51F2E1 it takes the entry's name (not the one asked for), builds the .toc, Bindings.xml and SavedVariables paths from it, and at 0x51F5AD signals `ADDON_LOADED` with it |

Every lookup by name ignores case: the hash 0x64B3F0 turns a-z into A-Z (and
`/` into `\`) before hashing, and 0x64A4C0 (`strnicmp`, 0x414310) compares. That
covers `AddOn_Register`'s "already known", dependencies, LoadWith,
`LoadAddOn`, and the lines of `AddOns.txt` (read at 0x51ECC0, looked up at
0x51EDF2). So the case only matters to Lua, which gets the entry's name in
`arg1`, `GetAddOnInfo`, error messages and `debugstack()`. Making the client's
lookups ignore case would change nothing: they already do.

## 2. The correction

The callback 0x51D7B0 is hooked: the corrected name is written over the folder's
in the scan's record (same length, only letters' case changes), then the
client's code runs. The entry is the one the client would have made for a folder
with the right name. Nothing on disk is renamed, and no path is rewritten.

- Addons from the MPQs (`Blizzard_*`) have the other callback, 0x51C910: never
  changed.
- A folder whose name the client already has is left alone, and its files are
  not read again.
- Packs added by `nestedaddons` are already named after their .toc.
- The list is kept until the next account login, so `/reload` and the character
  screen use the same names.

### Other DLLs

Addresses found in each DLL's file (the versions in the test client):

- ClassicAPI, nampower 5 and UnitXP v94 hook `ScanAddOns` 0x51C760 and call
  `AddOn_Register` for their own embedded addons: neither is touched.
- **ClassicAPI looks at the folders again at each `/reload`** (its
  `Rescan.cpp`), to add those created since the login: it calls 0x42AD10 itself
  with the callback 0x51D7B0. Replacing the address ScanAddOns pushes (at
  0x51C780), the first version of this fix, missed that path; the hook on the
  callback covers both.
- VanillaHelpers, SuperWoW, perf_boost, AuctionQueryThrottle and
  VanillaMultiMonitorFix have none of these addresses.

## 3. Which name is right

Only the folders with a .toc that has the same name but for case are looked at.
A folder with the .toc's exact spelling is never touched, and its files are not
read. For the others, in this order:

1. another folder has the same name but for case (a case-sensitive NTFS
   folder, Linux), or two .toc files fit: the folder's name, as always;
2. the addon's Lua or XML compares something (`==` or `~=`) with the quoted
   .toc's spelling: the .toc's; only with the folder's: the folder's;
3. the .toc is all in lower case: the folder's;
4. the code only writes the folder's spelling (quoted or in a path): the
   folder's;
5. else the .toc's.

Rule 2 is there because **the .toc can be the wrong one**. An author whose
folder is `AtlasLoot` with a `atlasloot.toc` tested `arg1 == "AtlasLoot"`: taking
the .toc's name would break an addon that works.

`Rabuffs\RABuffs.toc`, a real case: the addon compares its name with nothing and
builds its texture paths with `Interface\AddOns\RABuffs\`, so the .toc is right.

Checked on 61 installed addons: 60 have the same spelling on both sides, and
the 19 that compare a name with their own all use the .toc's spelling.

## 4. What is not corrected

- **The .toc was put in lower case too** (`pfquest\pfquest.toc`): the disk says
  nothing. Two ways out were looked at and left out:
  - a list of known addons: never complete, and forks rename theirs;
  - the spelling compared in the code: `arg1` is also the prefix of
    `CHAT_MSG_ADDON` messages, often the addon's name with another case
    (`arg1 == "TWTHREAT"`), so an addon that works could be renamed; and the
    Lua of every addon would have to be read at each login.

  The player has to rename the .toc (or the folder) as the addon's page writes
  it.
- Names that differ by more than case (`pfQuest-master`): the client itself
  does not list them, for lack of a .toc.
- Letters outside ASCII are not folded, as in the client's lookups.

## 5. Log, setting, status

`Logs\ducielperf.log`, at each account login, one line a name (from the test
below):

```
addoncase: pfquest -> pfQuest (the folder is written pfquest, its .toc pfQuest.toc; 59 KB of code read, 0.3 ms)
addoncase: CaseKeep left as it is (its .toc is Casekeep.toc): the addon's code uses the folder's spelling
```

`addoncase=0` in `ducielperf.cfg`, or Features tab, "Addon folders with the
wrong case"; applies at the next login. `/dperf status` has one line (in the
simple view only when a name was corrected). `DucielPerf_GetAddonCase()` returns
`{ on, active, folders, ms, list = { { folder, name, corrected, why }, ... } }`.

## 6. Checked in the game (19 Dec 2026)

Private test client, 8 other DLLs loaded, a copy of pfQuest 8.0.0 in a folder
`pfquest`:

| | Without | With |
|---|---|---|
| `GetAddOnInfo`, `arg1` of `ADDON_LOADED` | `pfquest` | `pfQuest` |
| A `VERSION:90000` message given to pfQuest's handler | `updatenotify.lua:37: attempt to compare nil with number` | stored, no error |
| `quest.lua:968: attempt to index field 'buttonOnline'` (same cause) | again and again after login | none |

The version message was given to the handler by a script: the test server had no
second player to send one.

With the correction:

- `Rabuffs\RABuffs.toc` becomes RABuffs, loads without an error and keeps its
  saved settings; a test folder `CaseKeep` with a `Casekeep.toc` keeps its name.
- An `AddOns.txt` written with the old names (`pfquest: disabled`) still turns
  the addons off, and packs that depend on them say `DEP_DISABLED`.
- SavedVariables are the same files with and without the correction, in both
  directions.
- A load-on-demand addon (`casetestlod\CaseTestLoD.toc`) loads by either
  spelling, and through another addon's `## Dependencies: casetestlod`.
- Same names after `/reload`, and after a logout to the character screen and
  back. A folder created during the session is corrected at the next `/reload`.
- Time: 3.5 ms for 68 folders, three corrected names included.

Not checked in the game: two folders that differ only by case and case-sensitive
file systems (NTFS flag, Wine on Linux), only in `tests/test_addoncase.cpp`; and
the player's own installation.
