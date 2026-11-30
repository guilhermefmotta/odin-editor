// A file's kind as the macOS-style explorer shows it: a short colored word in place of an
// icon ("go" cyan, "xml" orange, "h" purple, "md" gray...). Pure: no Raven, unit tested.
#pragma once

#include <cstdint>
#include <string_view>

namespace ed {

struct FileKind {
	const char* word = nullptr; // nullptr: no word (an icon instead)
	uint32_t light = 0, dark = 0; // its color (0xRRGGBB) on a light and on a dark theme
};

// by whole name first (Dockerfile, Makefile, go.mod), then by extension
FileKind file_kind(std::string_view name);

} // namespace ed
