// Files embedded in the DLL and served to the game's file system as if they
// were in its MPQ archives (addon files, marker models and textures).
#pragma once

#include <stddef.h>
#include <stdint.h>

struct EmbeddedFile {
    const char *path; // game path, backslash-separated, compared case-insensitively
    const unsigned char *data;
    const unsigned char *end;
    int module;       // ModuleId that owns the file; served only while that module is active (-1: always)
    size_t size() const { return (size_t)(end - data); }
};

extern const EmbeddedFile g_embedded_files[];
extern const size_t g_embedded_file_count;

// Embedded addons registered with the game's addon list at login.
struct EmbeddedAddon {
    const char *name;
    int module;
    bool hidden; // excluded from the in-game addon list
};

extern const EmbeddedAddon g_embedded_addons[];
extern const size_t g_embedded_addon_count;
