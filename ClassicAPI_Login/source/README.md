# Octo GlueXML

Custom login and character-select UI for [Octo](https://octowow.st). Overlays
a small subset of the stock glue files with three features; everything else in
`Interface/GlueXML/` is loaded unchanged from the base MPQs.

## Features

- **Saved-account login.** The login screen shows a paged list of the
  accounts that you saved on this realmlist, each with the date of its last
  login. Click a row to fill in the
  account name: the password field closes, and Login uses the saved
  credentials. To type a new password for a saved account, click "Change
  password". "Remove account" deletes the selected account from the list.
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

### Saved login — C_Login

The password does not go into Lua or `WTF/`. The login button gives
`C_Login.Login` the password edit box itself. ClassicAPI reads the password
in C and then empties the edit box.

An account is saved when a login with a typed password succeeds and
"Remember account name" is checked. ClassicAPI saves the hash that the login
server accepts, not the password, in the Windows Credential Manager. A
failed login saves nothing.

| Binding | Purpose |
|---|---|
| `C_Login.Login(name, AccountLoginPasswordEdit)` | Logs in with a typed password. |
| `C_Login.CachedLogin(name)` | Logs in with the saved credentials of `name`. |
| `C_Login.GetCachedCredentials()` | Returns the saved account names on this realmlist, upper case and sorted. |
| `C_Login.GetLastLoginTime(name)` | Returns when `name` last logged in (seconds since 1970), or nil. Shown as the "Last logged in" line. |
| `C_Login.DeleteCachedCredentials(name)` | Deletes the saved credentials of `name` (the "Remove account" button). |
| `GetSavedAccountName()` / `SetSavedAccountName(name)` | The stock "Remember account name" value. The login screen fills it in at startup, and it decides if a login gets saved. |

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
