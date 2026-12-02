/*
 * hostcompat.h - force-included (-include) into every source of the Linux
 * host build of the Electra One mk1 firmware.
 *
 * Differences between the Teensy toolchain (newlib, arm-none-eabi) and the
 * host's glibc that are easier to bridge here than in each header.
 * The idea is from cynthian/port host/shim/hostcompat.h, at 11dc641.
 */
#pragma once

#ifndef ELECTRA_HOST
#define ELECTRA_HOST 1
#endif

/* glibc declares exp10(), strcasecmp() etc. only with _GNU_SOURCE, which g++
 * defines; for C sources too */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

/* Lua's own writes to stdout and stderr (print's fallback, lua_writeline,
 * the panic and warning messages): into the host's log instead, so stdout
 * carries only the ready line and the library writes to neither
 * (host/bsp/hosttasks.cpp, hostLogf) */
#ifdef __cplusplus
extern "C" {
#endif
void host_lua_write(const char *text, unsigned long length);
void host_lua_writef(const char *format, const char *argument);
#ifdef __cplusplus
}
#endif
#define lua_writestring(s, l) host_lua_write((s), (unsigned long)(l))
#define lua_writeline() host_lua_write("\n", 1)
#define lua_writestringerror(s, p) host_lua_writef((s), (p))

/* ThreadSanitizer (-DSANITIZE_THREAD=ON) cannot follow Lua's _setjmp and
 * _longjmp here ("can't find longjmp buf", then a CHECK failure, at the
 * first pcall that catches an error; TODO.md): in that build Lua raises
 * its errors with the compiler's own __builtin_setjmp/__builtin_longjmp,
 * which TSan does not intercept (it only loses the skipped frames of its
 * shadow stack, used for reports). lib/lua/ldo.c takes these when they are
 * defined. */
#if defined(HOST_TSAN_LUA) && !defined(__cplusplus)
typedef void *host_lua_jmpbuf[5];
#define LUAI_THROW(L, c) __builtin_longjmp((c)->b, 1)
#define LUAI_TRY(L, c, a)                \
    if (__builtin_setjmp((c)->b) == 0) { \
        a                                \
    }
#define luai_jmpbuf host_lua_jmpbuf
#endif
