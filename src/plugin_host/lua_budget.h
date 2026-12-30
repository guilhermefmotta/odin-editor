/* Included before lstrlib.c and ltablib.c (cmake/plugin_host.cmake, -include / /FI): their loops in C
** report to the plugin's budget. The count hook only runs between instructions of Lua, so without
** this one call could run for ever: string.find with a backtracking pattern, string.rep("", 1 << 60),
** table.move over a huge range, table.insert with a lying __len... The vendored sources stay
** unmodified: luai_unlikely is Lua's own override point (luaconf.h) and is tested at every step of
** the pattern matcher; the rest are the functions those loops call. */
#ifndef ODIN_LUA_BUDGET_H
#define ODIN_LUA_BUDGET_H

#define LUA_LIB
#include "lprefix.h"

#include <stddef.h>
#include <string.h>

/* src/plugin_host/lua_plugin.cpp: raises a Lua error when the running plugin is out of budget */
void odin_lua_tick(size_t work);

#define luai_likely(x) (x)
#define luai_unlikely(x) (odin_lua_tick(1), (x))

#include "lua.h"

static inline int odin_lua_memcmp(const void* a, const void* b, size_t n) {
	odin_lua_tick(1 + n / 1024);
	return memcmp(a, b, n);
}
static inline void* odin_lua_memcpy(void* to, const void* from, size_t n) {
	odin_lua_tick(1 + n / 1024);
	return memcpy(to, from, n);
}
#undef memcmp
#undef memcpy
#define memcmp(a, b, n) odin_lua_memcmp(a, b, n)
#define memcpy(a, b, n) odin_lua_memcpy(a, b, n)
#define lua_geti(L, index, n) (odin_lua_tick(1), (lua_geti)(L, index, n))
#define lua_seti(L, index, n) (odin_lua_tick(1), (lua_seti)(L, index, n))

#endif
