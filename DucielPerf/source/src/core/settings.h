// All ducielperf.cfg settings in one table, for the in-game settings addon
// (assets/addons/DucielPerf). Settings apply live where the code allows it
// (the hooks were installed at startup); the others are saved and apply at
// the next start.
//
// Lua:
//   DucielPerf_SettingInfo(i) -> key, label, group, isBool, value, saved, default,
//                                min, max, live, available, pending, help,
//                                layoutGroup, tier, driven, position   (nil past the end)
//       value: what is running now; saved: what ducielperf.cfg says;
//       live: changes apply at once; available: the module could be loaded
//       (not owned by another DLL); pending: saved differs from running
//       (a restart is needed); layoutGroup: the settings window group (DucielPerf_GroupInfo);
//       tier: "basic", "expert" or "hidden"; driven: switched by its group's checkbox;
//       position: order in the window
//   DucielPerf_GroupInfo(i) -> id, page, label, help, kind ("switch" / "list"), expertOnly
//   DucielPerf_GetSetting(key) -> value, saved, pending
//   DucielPerf_SetSetting(key, value) -> value, pending   (saves to ducielperf.cfg)
#pragma once

void settings_init();        // DllMain, after the modules: applies settings with no module of their own
void settings_registerLua(); // with the other Lua functions
// Every setting except the addon's own (group "ui"): running value, saved value.
typedef void (*SettingFn)(const char *key, int value, int saved, bool available, bool pending, void *ctx);
void settings_forEach(SettingFn f, void *ctx);
// Applies a setting now without saving it to ducielperf.cfg (the replay benchmark's A/B
// runs in one session). False when the key is unknown, its module is not loaded or it
// applies only at the next start. *was (optional): the running value before.
bool settings_applyLive(const char *key, int value, int *was);
