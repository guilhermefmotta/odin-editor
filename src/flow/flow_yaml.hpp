// The YAML the flow files are written in (.odin/flows/*.yml), read into the editor's Json. A
// subset, enough for configuration: block mappings and sequences (nested by indentation), flow
// collections ([a, b], { k: v }, over several lines too), plain / 'single' / "double" quoted
// scalars, block scalars (| and >, with - / +), comments. Not supported (an error says so):
// anchors, aliases, tags, several documents, complex keys. Pure code (unit tested).
#pragma once

#include "core/json.hpp"

#include <string>
#include <string_view>

namespace ed::flow {

struct YamlError {
	int line = 0; // 1-based, 0: the whole document
	std::string message;
};

// the document as Json (true / false / null / ~ / numbers typed; everything else a string);
// nullopt with `error` set when it is not the YAML this reads
std::optional<Json> parse_yaml(std::string_view text, YamlError& error);

} // namespace ed::flow
