// Replay sandbox (1.0): while a replay runs, files the addons and the game write into
// CustomData\, Imports\ and the combat / chat logs go to Replays\Sandbox\ instead.
// See replaysandbox.cpp and docs/netreplay.md.
#pragma once

namespace replaysandbox {
// Startup (netrec::install, inside the config cache): queues the file API detours unless
// replay_sandbox=0. game_dir: the WoW folder with its trailing backslash (nullptr: the
// game's own). bench_session: netplay=1 at startup, the whole game is sandboxed.
bool install(const wchar_t *game_dir, bool bench_session);
// netrec: a replay starts (on) or is left for live play (off).
void setReplaying(bool on);
bool active(); // redirecting now
bool installed();
// Test hook: files redirected since the sandbox was last emptied.
unsigned redirectedFiles();
} // namespace replaysandbox
