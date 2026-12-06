# Octo GlueXML

Custom login and character-select UI for [Octo](https://octowow.st). Overlays
a small subset of the stock glue files with three features; everything else in
`Interface/GlueXML/` is loaded unchanged from the base MPQs.

## Features

- **Saved-account login.** The login screen shows a scrollable list of
  previously-used accounts with their last-used timestamp. Clicking a row fills
  the account name and hides the password field; a login without a typed
  password logs in using the credential stored in the Windows Credential
  Manager. A "Change password" button reveals the field on demand when you
  need to update a saved credential.
- **Character reordering.** Hold on a character in the select screen for half
  a second to enter drag mode, then move it up or down. Hovering the selected
  character also shows up/down arrows, as in the modern client (art in `Art/`,
  converted to TGA from the Classic client's `Glue-Char-Up/Down` BLPs). Order
  is saved per-realm and restored on the next login.

## ClassicAPI dependency

The saved-login and character-order features rely on Lua bindings exposed by
the ClassicAPI DLL, which is loaded alongside the client. The UI still loads
without the DLL:

- **Login** hides the saved-account list and logs in with the stock
  `DefaultServerLogin(name, password)`. The last account name is still
  pre-filled through the stock `GetSavedAccountName` / `SetSavedAccountName`.
- **Character select** works as usual, but the order is not saved.

### Saved login — Windows Credential Manager

Passwords never live in Lua or in `WTF/`. They go straight from the password
field into the OS credential vault, and login submits are dispatched from C so
the plaintext never crosses back.

| Binding | Purpose |
|---|---|
| `SaveAccount(name, password)` | Writes a credential-vault entry. Called when the user types a password (either a first-time save or a "Change password" update). |
| `LoginWithSavedAccount(name)` | C-side dispatch of the login using the vault password for `name`. |
| `GetSavedAccounts()` | Returns `{ {name=…, lastUsed=epochSeconds}, … }` — `lastUsed` is the Windows `LastWritten` timestamp on the vault entry, auto-refreshed by `LoginWithSavedAccount`. |
| `DeleteAccount(name)` | Removes a vault entry (backs the "Remove account" button). |
| `GetSavedAccountName()` / `SetSavedAccountName(name)` | Persists just the *last-used* account name (via `SavedVariables`) so the same row is pre-selected on next launch. No password, no character map — those were dropped alongside the plaintext store. |

### Character sort order — per-realm WTF persistence

| Binding | Purpose |
|---|---|
| `SaveCharacterOrder(translationTable)` | Saves the on-screen order: entry `i` is the charID shown at position `i`. |

After each move the code calls `SaveCharacterOrder`. ClassicAPI saves the
order by character GUID, so renames keep their place, and the client loads
the list in that order the next time it arrives. `CHARACTER_LIST_UPDATE`
therefore starts from an identity translation table. Deleted characters drop
out of the order and new characters show after the saved ones.

## Releases

Push a `v*` tag to trigger the
[mpq-packager](https://octowow.st/git/paste/mpq-packager) Gitea Action
(`.gitea/workflows/release.yml`), which packages this repo into a
`patch-Z.mpq` via StormLib according to `mpq.yaml`. `Z` sorts after Blizzard's
stock MPQs, so its files win on conflict. Only `.lua`, `.xml`, and `.toc`
files are placed in the MPQ — this README, workflow files, and build config
are excluded.
