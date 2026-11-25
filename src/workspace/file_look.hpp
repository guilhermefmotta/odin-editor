// The icon and its tint for a file or folder of the explorer: by whole name, then by
// extension (tables: a new kind is one line). Pure: no Raven, unit tested.
#pragma once

#include <cstdint>
#include <string_view>

namespace ed {

struct FileLook {
	const char* icon = "file"; // an icon of ui/icons
	uint32_t tint = 0;         // 0xRRGGBB
};

FileLook file_look(std::string_view name, bool is_dir, bool open);

} // namespace ed
