// An open file: a Raven TextEditor widget (which holds the text) and the
// state around it. The widget belongs to the tab view of its pane.
#pragma once

#include <Raven.h>

#include <compare>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

struct TextPos {
	int line = 0, column = 0; // 0-based; column in bytes of UTF-8
	auto operator<=>(const TextPos&) const = default;
};

struct TextRange {
	TextPos from, to;
	bool empty() const { return from == to; }
};

// an underline in the text (diagnostic, breakpoint, current line of the debugger)
struct Marker {
	int line = 0, from_column = 0, to_column = -1; // to_column -1: to the end of the line
	RMarkerKind kind = R_MARKER_INFO;
	std::string message;
};

class Document {
public:
	Document(int pane, int untitled_number);
	Document(const Document&) = delete;
	Document& operator=(const Document&) = delete;

	Rid editor() const { return editor_; }
	int pane() const { return pane_; }
	void set_pane(int pane) { pane_ = pane; }

	const fs::path& path() const { return path_; }
	void set_path(const fs::path& path);
	bool untitled() const { return path_.empty(); }
	int untitled_number() const { return untitled_number_; }
	bool modified() const { return modified_; }
	void set_modified(bool modified) { modified_ = modified; }
	// "main.c  ●" for the tab
	std::string title() const;
	std::string name() const;

	// disk state, to notice edits made by other programs
	void remember_disk_state();
	bool changed_on_disk() const;

	// a file of a remote target (ssh://, wsl://: docs/remote.md), read and written through its
	// Host; its changes are pushed by the server's watcher, never looked for on this disk
	bool remote() const { return remote_; }
	// a remote file as it was read or saved last: what a save expects to find there (else CONFLICT)
	void set_remote_stamp(uint64_t size, int64_t mtime_ns) {
		has_remote_stamp_ = true;
		remote_size_ = size;
		remote_mtime_ = mtime_ns;
	}
	void clear_remote_stamp() { has_remote_stamp_ = false; }
	bool has_remote_stamp() const { return has_remote_stamp_; }
	uint64_t remote_size() const { return remote_size_; }
	int64_t remote_mtime() const { return remote_mtime_; }

	char git_status() const { return git_status_; }
	void set_git_status(char status) { git_status_ = status; }

	// ---- text (views are valid until the next edit) ----
	std::string_view text() const;
	int length() const;
	int line_count() const;
	std::string_view line(int index) const;
	// replaces everything: no undo step, no changed callback
	void set_text(std::string_view text);
	// as typed: one undo step, changed callback
	void insert(std::string_view text);
	void replace(const TextRange& range, std::string_view text);

	TextPos cursor() const;
	void set_cursor(TextPos pos);
	void select(TextPos from, TextPos to);
	bool selection(TextRange& range) const; // false when nothing is selected
	std::string selected_text() const;
	void scroll_to_line(int line);
	void focus();

	// Several modules underline the same editor (LSP, debugger...): each one
	// owns a set and replaces only it. Raven has one list, so all sets are applied again.
	void set_markers(std::string_view owner, std::vector<Marker> markers);

	std::string language() const;
	void set_language(const char* name);

private:
	Rid editor_ = R_INVALID_ID;
	int pane_ = 0;
	fs::path path_;
	int untitled_number_ = 0;
	bool modified_ = false;
	fs::file_time_type disk_time_{};
	std::uintmax_t disk_size_ = 0;
	char git_status_ = 0;
	bool remote_ = false, has_remote_stamp_ = false;
	uint64_t remote_size_ = 0;
	int64_t remote_mtime_ = 0;
	std::vector<std::pair<std::string, std::vector<Marker>>> markers_;
};

} // namespace ed
