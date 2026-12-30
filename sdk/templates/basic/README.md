# Hello (an Odin plugin template)

Copy this folder, rename the `id` in `odin-plugin.toml` (and the command ids that start with it),
then run it from source:

    odin-editor --plugin-dev path/to/your-plugin

Every save loads it again. "Plugins: Show Plugin Log" shows what it logs and its errors. The API is
in `sdk/lua/odin.lua` (point `.luarc.json`'s `workspace.library` at it for completion with
lua-language-server) and the guide is `docs/plugins.md`.
