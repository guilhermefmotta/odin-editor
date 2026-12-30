// The one thing the host needs from inside Lua (its headers are kept out of the other files).
#include "lprefix.h"

#include "lua.h"

#include "lstate.h"

namespace ed::plugin_host {

// Lua turns hooks off while a hook runs, and an error raised in one leaves them off for what runs
// before the error is caught: xpcall's message handler, the __close of a coroutine being closed. An
// endless loop there would never meet the budget again, so they are on before the error is raised.
void allow_hooks(lua_State* L) { L->allowhook = 1; }

} // namespace ed::plugin_host
