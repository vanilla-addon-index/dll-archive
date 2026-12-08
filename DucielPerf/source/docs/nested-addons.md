# Nested addons (setting nestedaddons, 0.9.28)

Goal: make the 1.12.1 (5875) client list load-on-demand packs that live inside
their parent addon's folder (`Interface\AddOns\BigWigs\Raids\MC\BigWigs_MC.toc`),
without the folder junctions from `link-lod-addons.bat`.

Everything below comes from WoW.exe disassembly. Built in 0.9.28 (src/core/nestedaddons.cpp, rules in
nestedaddons_core.h, tests/test_nestedaddons.cpp); not yet tested in game.

One change from the first study: a pack is found by its `.toc` file name, not
its folder name (`Raids\MC\BigWigs_MC.toc`: the folder is `MC`). The path hook
is on the resolver 0x647E60 (covers 0x6477C0 and 0x648A30 at once), and the
hooks are only installed while the setting is on.

## 1. How the client builds its addon list

| Address | What |
|---|---|
| 0x46AFC0... 0x46B084 | Account login (copies the account name to 0xB41DB0, wipes the password), then `jmp 0x51C740` |
| 0x51C740 | `AddOns_Init(ecx = account name)`: clears the list (0x51FA40), stores the name at 0xBE1C0C, calls the scan, sets 0xBE1C08 = 1 |
| 0x51C760 | The scan |
| 0x51C777 | `call 0x401470(ecx = 6, edx = "Interface\AddOns\", cb 0x51C910)`: files inside the MPQs. The callback takes every `*.toc`, cuts the path after `Interface\AddOns\` at the first `\` or `/`, and passes the folder name on |
| 0x51C78F | `call 0x42AD10(ecx = "Interface\AddOns\", edx = "*", cb 0x51D7B0)`: the folders on disk. The callback keeps directories not starting with `.` and passes their name on |
| 0x51C794... | One pass over every entry: each name in an entry's array at +0x5C/+0x60 (LoadWith) gets that entry added to the target's list at +0x88 |
| 0x51C9B0 | `AddOn_Register(ecx = name)`, the one place an addon is created |

`AddOn_Register(name)`:
- If the name is already in the hash 0xBE1B60 / 0xBE1B7C (case-insensitive), it returns. The first one registered wins.
- Otherwise it formats `Interface\AddOns\%s\%s.toc` (0x853840) with the name twice, loads it with 0x648620, and returns if that fails.
- It creates the entry, copies the name to +0x14, and parses the `## ` lines:
  - `Interface`, `Title`, `Notes`, `Author`, `Version`, `X-*` (metadata table at +0x98);
  - `Revision`;
  - `OptionalDeps`, `RequiredDeps` / `Dependencies` / `Dep*`, `LoadWith`, `LoadOnDemand`...

**The entry stores only the name, never a folder.**

## 2. Paths are always rebuilt from the name

Every later use formats the path again from the name:
- loading the addon, at 0x51F3D1: `Interface\AddOns\%s\%s.toc`, then the TOC loader 0x6EDB90;
- the load-time checks at 0x51DB97: `.toc` and `Interface\AddOns\%s\Bindings.xml` (0x8538A0), checked by 0x6F10F0;
- `Bindings.xml` again at 0x51F400.

The TOC loader 0x6EDB90 takes the directory as everything up to the last `\` of
the path it was given. It opens each listed file as `<dir><file>`, and XML
`file=` includes work the same way. So every file of a pack is opened as
`Interface\AddOns\BigWigs_MC\...`.

**So entries cannot carry a different folder.** The files have to be redirected, and the client already funnels opens through one place:

| Address | Role |
|---|---|
| 0x647E60 | Path resolver. Called by openFileWithOptions 0x6477C0 (at 0x6477FC) and by file-exists 0x648A30 (at 0x648A51). Nothing else calls it |
| 0x6477C0 | openFileWithOptions, already hooked in `files.cpp`. 0x648620 LoadFile goes through it (0x648636), and so do the TOC loader, XML, Lua, textures and sounds |
| 0x648A30 | File-exists (stdcall: path, flags). The addon code only uses it for `WTF\...\SavedVariables` files |

Rewriting the prefix `Interface\AddOns\<Pack>\` to `Interface\AddOns\<Parent>\<sub>\<Pack>\`
in the 0x6477C0 and 0x648A30 hooks covers every open, as does a single hook on 0x647E60.

## 3. Name, dependency and AddOns.txt handling

- **Dependencies, LoadWith, `LoadAddOn` / `GetAddOnInfo` / `IsAddOnLoadOnDemand`:** all look addons up by name in the same hash. A pack registered through `AddOn_Register` is the same kind of entry as a real one.
- **AddOns.txt** (`WTF\Account\%s\%s\%s\AddOns.txt`, then `WTF\Account\%s\AddOns.txt`; read at 0x51ECC0): lines are `Name: enabled|disabled`, keyed by name, so packs are saved like any addon.
- **SavedVariables** (`WTF\Account\%s\[%s\%s\]SavedVariables\%s.lua`): keyed by the addon name. A pack keeps the same file as with a junction, so switching between the two loses nothing.
- **The disk checks** in the addon code (0x42A4E0 at 0x51EFD1, 0x51F751, 0x51F84A, 0x51F99D, 0x51F9E8): `WTF` paths only, never the addon folder.

## 4. Timing

- The list is built at **account login**: 0x51C740 runs on every login to the account and starts from an empty list.
- The DLL is loaded at process start, so its hooks are in place well before that.
- `/reload` does not rescan, and neither does character select. So turning the option on or off takes effect at the next login.
- The redirect map must stay unchanged while the session runs.

## 5. Plan

**Injection:**
- Replace the call at 0x51C78F (disk scan) with a wrapper:
  1. call 0x42AD10 as before (real folders first, so they win);
  2. discover the packs: for each folder `Interface\AddOns\<A>`, look at subfolders one and two levels down, for `<Name>` starting with `<A>_` that contains `<Name>.toc`;
  3. skip a pack when `Interface\AddOns\<Name>` exists on disk (a junction or copy);
  4. add `<Name>` to the redirect map and call `AddOn_Register(<Name>)`.
- Doing it there, before the LoadWith pass at 0x51C794, makes the packs exactly like real addons.
- The packs come last in the list (higher indexes), which BigWigs does not care about.

**Redirect:**
- In the existing 0x6477C0 hook and a new 0x648A30 hook (or one hook on 0x647E60):
  - match the prefix case-insensitively, `\` or `/`;
  - only for names in the map;
  - copy into a local buffer and pass that on.

**Setting:**
- `nestedaddons` (default on), on the Features tab, marked "next login".

## 6. Risks and cost

- **If the redirect fails**, `AddOn_Register` cannot load the `.toc`, so the pack is not listed. That is the same as today without the junctions, with no crash.
- **Other DLLs hooking the same open functions** (VanillaFixes, SuperWoW): our hook rewrites the path and passes it on, so they see the real path.
- **Pack code that builds `Interface\AddOns\BigWigs_MC\...` paths itself** (textures, sounds) also goes through the redirect, so it works.
- **Startup cost:** one directory listing per addon, plus one more per level-1 subfolder. A few hundred `FindFirstFile` calls with a large addon set, about 10-30 ms at login (to be measured; it can be limited to the first level).
- **With the option off,** nothing changes. Pack entries left in AddOns.txt are ignored by the client like those of a removed addon.

## Effort

About a day:
- discovery and the redirect map as a host-testable core (`nestedaddons_core.h` with tests);
- the call-site patch at 0x51C78F;
- the path rewrite in the file hooks;
- the setting, `/dperf status` lines and the wiki page;
- then an in-game test with the BigWigs fork with no junctions, and again with the junctions present.
