// The file-kind word (workspace/file_kind) where files are listed: a tree row's icon slot,
// a Label in XML rows (AI / GIT CHANGES, the quick switcher). Theme-aware: the light or the dark shade.
#pragma once

#include "workspace/file_kind.hpp"

#include <Raven.h>

#include <format>
#include <string>
#include <string_view>

namespace ed {

inline uint32_t file_kind_rgb(const FileKind& k) { return Rtheme_is_dark() ? k.dark : k.light; }

// a tree row: its kind's word in place of the icon (none: the icon stays)
inline void set_tree_file_kind(Rid item, std::string_view name) {
	const FileKind k = file_kind(name);
	if (!k.word) return;
	const uint32_t c = file_kind_rgb(k);
	Rtree_item_set_icon_text(item, k.word, static_cast<float>((c >> 16) & 0xFF) / 255.0f, static_cast<float>((c >> 8) & 0xFF) / 255.0f,
		static_cast<float>(c & 0xFF) / 255.0f, 1.0f);
}

// XML of a Label with the word ("" when the file has no kind)
inline std::string file_kind_label_xml(std::string_view name, float size = 10.0f) {
	const FileKind k = file_kind(name);
	if (!k.word) return {};
	return std::format(R"(<Label Font="monospace" TextSize="{}" Color="#{:06X}" TextAlign="Center" Slot.VAlign="Center" Slot.Fill="1" MinWidth="22">{}</Label>)", size, file_kind_rgb(k),
		k.word);
}

} // namespace ed
