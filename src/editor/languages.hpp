// Languages Raven does not know out of the box (Odin, Go, TOML, Lua, shell,
// YAML), declared with Rlanguage_register so the TextEditor colors them.
// Keywords follow highlight.odin and languages/*.toml of the Odin editor.
#pragma once

namespace ed {

// Once, after Rinit. Calling it again does nothing.
void register_languages();

} // namespace ed
