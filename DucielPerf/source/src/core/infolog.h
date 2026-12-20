// Session info log: Logs\ducielperf_info.log (see infolog.cpp).
#pragma once

namespace infolog {
void startup();                    // DllMain, after settings_init: header and settings
void onGlue();                     // login screen (first time): game, DLLs, PC
void onNewLuaState(bool reload);   // in-game Lua state created (login, /reload)
void onSceneEnd();                 // main thread, every frame: loading screens, world entry block
void event(const char *fmt, ...);  // one line (any thread)
// 1.2, for a line written while the main thread is stuck, maybe inside the heap or with this
// log's lock: openDirect() opens the file once beforehand; direct() uses no lock and no heap.
void openDirect();
void direct(const char *text);
const char *characterName();      // "Name of Realm" after the world entry with info_names on, else "" (0.9.38)
int on();
int names();
int pc();
void setOn(bool v);
void setNames(bool v);
void setPc(bool v);
} // namespace infolog
