// A small read-only diff pane beside a list of files (Git Studio's changes and history, a merge
// request's changes): a LinePane with the unified rows of diff_view, a caption above it (the
// file, +/-), a muted line while nothing is selected. Painted only on change (no per-frame work).
#pragma once

#include "git/line_pane.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace ed {

class EditorApp;

class DiffPreview {
public:
	explicit DiffPreview(EditorApp& app);
	DiffPreview(const DiffPreview&) = delete;
	DiffPreview& operator=(const DiffPreview&) = delete;

	// the whole pane (caption + lines), to add to a host
	Rid widget() const { return root_; }
	// a unified diff of `path` (relative), its caption "name  folder  +3 −1"
	void show(std::string_view text, const std::string& path, const std::string& note = {});
	// nothing to show: a muted line ("Select a file")
	void message(const std::string& text);
	const std::string& path() const { return path_; }
	// double click / Enter in the lines; the caption's "Open" button
	std::function<void()> on_open;

private:
	EditorApp& app_;
	Rid root_ = R_INVALID_ID, title_ = R_INVALID_ID, folder_ = R_INVALID_ID, added_ = R_INVALID_ID, removed_ = R_INVALID_ID, open_ = R_INVALID_ID;
	std::unique_ptr<LinePane> pane_;
	std::string path_, text_, note_;
};

} // namespace ed
