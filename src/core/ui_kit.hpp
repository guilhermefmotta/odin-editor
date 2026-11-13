// Reusable interface pieces: a text prompt dialog, a confirmation, and the
// icon textures of ui/icons (SVG, tinted with the text color where drawn).
#pragma once

#include <Raven.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ed {

namespace fs = std::filesystem;

// Modal: a title, a single-line field, OK / Cancel. Empty optional when cancelled.
std::optional<std::string> prompt_text(Rid window, std::string_view title, std::string_view label, std::string_view initial);
bool confirm(Rid window, std::string_view title, std::string_view text);

class Icons {
public:
	void load(const fs::path& folder); // every *.svg of the folder
	// R_INVALID_ID when unknown
	Rid get(std::string_view name) const;
	// the icon for a file name (code, braces, file)
	Rid for_file(std::string_view name) const;

private:
	std::unordered_map<std::string, Rid> textures_;
};

} // namespace ed
