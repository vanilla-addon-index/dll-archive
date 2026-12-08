// Garbage-free luaL_Buffer: the core, shared by the DLL (strbuf.cpp, client
// API) and the tests (tests/test_strbuf.cpp, real Lua 5.0.3).
//
// Lua 5.0's luaL_Buffer collects bytes in a 512-byte array on the C stack.
// Each time it fills, the original pushes the chunk as a Lua string and keeps
// merging the pieces on the Lua stack into longer strings (adjuststack): every
// chunk and every merge is a Lua string that becomes garbage. table.concat
// produces about 5-6x the final size in garbage this way.
//
// Replacement: when the array fills, its bytes are appended to a C-heap
// buffer tied to the luaL_Buffer (by address). luaL_pushresult creates the one
// final Lua string from it. Same bytes in the same order, so the output is
// identical; nothing is left on the Lua stack while building (the original
// left lvl pieces there; callers never index them).
//
// Abandoned builds (a Lua error longjmps out of e.g. string.gsub) leave their
// C-heap buffer behind. luaL_buffinit releases every buffer at the same or a
// lower address: those belong to frames that have returned (the C stack grows
// down and a buffer is only used by the function that initialised it and
// functions it calls). Lua runs on one thread, so there is no locking.
//
// Api provides (all for the buffer's lua_State):
//   static size_t strlen(void *L, int idx);           lua_strlen
//   static const char *tostring(void *L, int idx);    lua_tostring
//   static void pop1(void *L);                        lua_settop(L, -2)
//   static void pushlstring(void *L, const char *s, size_t l);
//   static void outOfMemory(void *L);                 raises a Lua error
//   static void *alloc(size_t n); static void *grow(void *p, size_t n); static void release(void *p);
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace strbuf {

constexpr size_t BUFFER_SIZE = 512; // LUAL_BUFFERSIZE (BUFSIZ) of the client's MSVC build

struct Buffer { // luaL_Buffer, 32-bit layout
    char *p;
    int lvl;
    void *L;
    char buffer[BUFFER_SIZE];
};

struct Ext {
    uintptr_t key; // luaL_Buffer address; 0 = free slot
    char *data;
    size_t len, cap;
};

constexpr size_t KEEP_CAPACITY = 256 * 1024; // larger buffers are freed after use

template <class Api> struct Engine {
    Ext *ext = nullptr;
    size_t count = 0, cap = 0;
    // statistics
    uint64_t results = 0, spilled_results = 0, spilled_bytes = 0;

    size_t live() const {
        size_t n = 0;
        for (size_t i = 0; i < count; i++) n += ext[i].key != 0;
        return n;
    }

    void freeSlot(Ext &e) {
        e.key = 0;
        e.len = 0;
        if (e.cap > KEEP_CAPACITY) {
            Api::release(e.data);
            e.data = nullptr;
            e.cap = 0;
        }
    }

    Ext *find(Buffer *B) {
        for (size_t i = 0; i < count; i++)
            if (ext[i].key == (uintptr_t)B) return &ext[i];
        return nullptr;
    }

    Ext *findOrCreate(Buffer *B) {
        if (Ext *e = find(B)) return e;
        for (size_t i = 0; i < count; i++)
            if (!ext[i].key) {
                ext[i].key = (uintptr_t)B;
                return &ext[i];
            }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            Ext *n = (Ext *)(ext ? Api::grow(ext, ncap * sizeof(Ext)) : Api::alloc(ncap * sizeof(Ext)));
            if (!n) Api::outOfMemory(B->L);
            ext = n;
            cap = ncap;
        }
        Ext &e = ext[count++];
        e.key = (uintptr_t)B;
        e.data = nullptr;
        e.len = e.cap = 0;
        return &e;
    }

    void append(Buffer *B, Ext *e, const char *s, size_t l) {
        if (!l) return;
        if (e->len + l > e->cap) {
            size_t ncap = e->cap ? e->cap : 4096;
            while (ncap < e->len + l) ncap *= 2;
            char *n = (char *)(e->data ? Api::grow(e->data, ncap) : Api::alloc(ncap));
            if (!n) Api::outOfMemory(B->L);
            e->data = n;
            e->cap = ncap;
        }
        memcpy(e->data + e->len, s, l);
        e->len += l;
    }

    // Moves the bytes in B->buffer to the C-heap buffer.
    void flush(Buffer *B) {
        size_t n = (size_t)(B->p - B->buffer);
        if (!n) return;
        append(B, findOrCreate(B), B->buffer, n);
        B->p = B->buffer;
    }

    size_t space(Buffer *B) const { return (size_t)(B->buffer + BUFFER_SIZE - B->p); }

    // --- luaL_* replacements ---

    void buffinit(void *L, Buffer *B) {
        B->p = B->buffer;
        B->lvl = 0;
        B->L = L;
        for (size_t i = 0; i < count; i++)
            if (ext[i].key && ext[i].key <= (uintptr_t)B) freeSlot(ext[i]);
    }

    char *prepbuffer(Buffer *B) {
        flush(B);
        return B->buffer;
    }

    void addlstring(Buffer *B, const char *s, size_t l) {
        if (l <= space(B)) {
            memcpy(B->p, s, l);
            B->p += l;
            return;
        }
        flush(B);
        append(B, findOrCreate(B), s, l);
    }

    void addstring(Buffer *B, const char *s) { addlstring(B, s, strlen(s)); }

    // Adds the value on top of the stack (string or number) and pops it.
    void addvalue(Buffer *B) {
        void *L = B->L;
        size_t l = Api::strlen(L, -1); // converts a number in place, like the original
        const char *s = l ? Api::tostring(L, -1) : nullptr;
        if (l <= space(B)) {
            if (l) memcpy(B->p, s, l);
            B->p += l;
        } else {
            flush(B);
            append(B, findOrCreate(B), s, l);
        }
        Api::pop1(L);
    }

    void pushresult(Buffer *B) {
        results++;
        Ext *e = find(B);
        if (!e || !e->len) {
            Api::pushlstring(B->L, B->buffer, (size_t)(B->p - B->buffer));
        } else {
            flush(B);
            spilled_results++;
            spilled_bytes += e->len;
            Api::pushlstring(B->L, e->data, e->len);
        }
        if (e) freeSlot(*e);
        B->p = B->buffer;
        B->lvl = 1; // as the original: one value (the result) on the stack
    }
};

} // namespace strbuf
