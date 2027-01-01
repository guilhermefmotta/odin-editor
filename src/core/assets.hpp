// The interface files (ui/: layouts, theme, icons, fonts) are compiled into the
// executable, so a release is a single file on every platform. They are mounted
// under a folder path (next to the executable) in Raven's memory files: Raven
// reads XML, themes, fonts and textures from there as if they were on disk, and
// the relative paths inside the XML resolve the same way.
//
// Debug builds use the ui/ folder of the source tree instead (live reload).
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

namespace assets {

struct EmbeddedFile {
	const char* path; // relative to ui/ (bundled_skills/), '/' separators
	const unsigned char* data;
	size_t size;
};

namespace generated {
extern const EmbeddedFile kFiles[];
extern const size_t kFileCount;
} // namespace generated

// bundled_skills/: the skills every copy of Odin comes with (installed at start: hub::install_bundled_skills)
namespace bundled_skills {
extern const EmbeddedFile kFiles[];
extern const size_t kFileCount;
} // namespace bundled_skills

// registers every embedded file under root (a folder that need not exist)
void mount(const fs::path& root);
bool mounted();

// a file of the interface: embedded when mounted, else from disk
bool read(const fs::path& path, std::string& out);
bool exists(const fs::path& path);
// the files directly inside a folder of the interface with that extension (".svg")
std::vector<fs::path> list(const fs::path& folder, const std::string& extension);

} // namespace assets
} // namespace ed
