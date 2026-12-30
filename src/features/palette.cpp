#include "features/palette.hpp"
#include "workspace/file_kind_ui.hpp"

#include "app/editor_app.hpp"
#include "core/profile.hpp"
#include "core/files.hpp"
#include "core/fuzzy.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "features/outline.hpp"
#include "workspace/explorer.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <format>
#include <unordered_map>

namespace ed {

namespace {

// one result row; the names are looked up inside each row
constexpr const char* kRowXml = R"(
<Border Class="palrow" Padding="10,6">
	<HBox Spacing="12">
		<Border Name="r.icobox" Padding="4" Slot.VAlign="Center"><HBox><Image Name="r.icon" Width="18" Height="18"/><Label Name="r.kind" Font="monospace" TextSize="10.5" TextAlign="Center" MinWidth="18" Slot.VAlign="Center" Visibility="Collapsed"/></HBox></Border>
		<VBox Slot.Fill="1" Slot.VAlign="Center" Spacing="2">
			<HBox Spacing="8">
				<Label Name="r.name" Markdown="true" Wrap="false" Slot.Fill="1" Slot.VAlign="Center"/>
				<Border Name="r.badgebox" Class="chip-violet" Padding="5,0" Slot.VAlign="Center"><Label Name="r.badge" FontSize="10" Class="t-amber"/></Border>
				<Border Name="r.langbox" Class="chip" Padding="6,0" Slot.VAlign="Center"><Label Name="r.lang" FontSize="10" Class="muted"/></Border>
			</HBox>
			<Label Name="r.path" Class="muted" FontSize="12"/>
		</VBox>
		<Label Name="r.meta" Class="muted" FontSize="12" Slot.VAlign="Center"/>
		<Label Name="r.active" Class="t-cyan" FontSize="12" Slot.VAlign="Center">Active  ↵</Label>
	</HBox>
</Border>)";

std::string escape_markdown(std::string_view text) {
	std::string out;
	out.reserve(text.size() + 8);
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		const bool special = c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' || c == ']' || c == '#' || c == '<' ||
			c == '>' || c == '~' || c == '|' || c == '!' || ((c == '-' || c == '+') && i == 0);
		if (special) out += '\\';
		out += c;
	}
	return out;
}

// "name" with the matched bytes in **bold**
std::string highlighted(const std::string& name, const std::vector<int>& matched) {
	if (matched.empty()) return escape_markdown(name);
	std::string out;
	size_t m = 0;
	size_t i = 0;
	while (i < name.size()) {
		if (m < matched.size() && static_cast<size_t>(matched[m]) == i) {
			// a matched character: all of its UTF-8 bytes (core/fuzzy gives the offset of its first one)
			size_t end = i;
			while (m < matched.size() && static_cast<size_t>(matched[m]) == end) {
				++m;
				++end;
				while (end < name.size() && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) ++end;
			}
			// a bold run never starts or ends with a space ("** Resume**" would be literal stars)
			size_t a = i, b = end;
			while (a < b && name[a] == ' ') ++a;
			while (b > a && name[b - 1] == ' ') --b;
			out += escape_markdown(std::string_view(name).substr(i, a - i));
			if (b > a) out += "**" + escape_markdown(std::string_view(name).substr(a, b - a)) + "**";
			out += escape_markdown(std::string_view(name).substr(b, end - b));
			i = end;
		} else {
			size_t end = i + 1;
			while (end < name.size() && !(m < matched.size() && static_cast<size_t>(matched[m]) == end)) ++end;
			out += escape_markdown(std::string_view(name).substr(i, end - i));
			i = end;
		}
	}
	return out;
}

std::string human_size(std::uintmax_t bytes) {
	if (bytes < 1024) return std::format("{} B", bytes);
	if (bytes < 1024 * 1024) return std::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
	return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

std::string human_age(fs::file_time_type when) {
	using namespace std::chrono;
	const auto age = duration_cast<seconds>(fs::file_time_type::clock::now() - when).count();
	if (age < 60) return "just now";
	if (age < 3600) return std::format("{}m ago", age / 60);
	if (age < 86400) return std::format("{}h ago", age / 3600);
	if (age < 2 * 86400) return "Yesterday";
	if (age < 30 * 86400) return std::format("{}d ago", age / 86400);
	return std::format("{}mo ago", age / (30 * 86400));
}

std::string extension_chip(std::string_view name) {
	const size_t dot = name.rfind('.');
	if (dot == std::string_view::npos || dot == 0 || name.size() - dot > 6) return {};
	std::string ext(name.substr(dot + 1));
	for (char& c : ext) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	if (ext == "H" || ext == "HPP") return ext;
	return ext;
}

const char* symbol_letter(SymbolKind kind) {
	switch (kind) {
	case SymbolKind::Type: return "S";
	case SymbolKind::Func: return "P";
	case SymbolKind::Const: return "C";
	case SymbolKind::Var: return "V";
	case SymbolKind::Field: return "F";
	case SymbolKind::Import: return "I";
	case SymbolKind::Package: return "M";
	}
	return "";
}

} // namespace

struct Palette::FileSnapshot {
	// relative, '/'; shared between keystrokes (copied only when the index changes)
	std::shared_ptr<const std::vector<std::string>> paths;
	std::unordered_map<std::string, int> recent;    // relative path -> rank (0 most recent)
	WorkspaceRoots roots;
};

// ---------------------------------------------------------------------------
//  Building and placing
// ---------------------------------------------------------------------------

bool Palette::build() {
	if (root_ != R_INVALID_ID) return true;
	const std::string path = files::generic(app_.ui_dir() / "panels" / "palette.xml");
	root_ = Rwidget_create_from_xml_file(path.c_str());
	if (root_ == R_INVALID_ID) return false;
	input_ = find_widget(root_, "pal.input");
	count_ = find_widget(root_, "pal.count");
	hint_ = find_widget(root_, "pal.hint");
	list_ = find_widget(root_, "pal.list");
	rows_box_ = find_widget(root_, "pal.rows");
	empty_ = find_widget(root_, "pal.empty");
	drag_ = std::make_unique<Draggable>(Draggable::Kind::Popup, root_,
		std::initializer_list<Rid>{ find_widget(root_, "pal.header"), find_widget(root_, "pal.footer") });
	if (const Rid icon = find_widget(root_, "pal.icon"); icon != R_INVALID_ID) {
		Rimage_set_texture(icon, app_.icons().get("search"));
	}
	for (Row& row : rows_) {
		row.box = Rwidget_create_from_xml(kRowXml, std::char_traits<char>::length(kRowXml));
		if (row.box == R_INVALID_ID) return false;
		Rwidget_add_child(rows_box_, row.box);
		row.icon = Rwidget_find(row.box, "r.icon");
		row.kind = Rwidget_find(row.box, "r.kind");
		row.name = Rwidget_find(row.box, "r.name");
		row.badge_box = Rwidget_find(row.box, "r.badgebox");
		row.badge = Rwidget_find(row.box, "r.badge");
		row.lang_box = Rwidget_find(row.box, "r.langbox");
		row.lang = Rwidget_find(row.box, "r.lang");
		row.path = Rwidget_find(row.box, "r.path");
		row.meta = Rwidget_find(row.box, "r.meta");
		row.active = Rwidget_find(row.box, "r.active");
		Rimage_set_tint_text(row.icon, R_TRUE);
		Rwidget_set_event_callback(row.box, &Palette::on_row_event, this);
		set_visible(row.box, false);
	}
	mode_box_ = find_widget(root_, "pal.mode.box");
	mode_label_ = find_widget(root_, "pal.mode");
	scope_box_ = find_widget(root_, "pal.scope.box");
	scope_label_ = find_widget(root_, "pal.scope");
	Rtext_input_set_changed_callback(input_, &Palette::on_changed, this);
	Rwidget_set_event_callback(input_, &Palette::on_input_event, this);
	return true;
}

void Palette::place() {
	int width = 0, height = 0;
	Rwindow_get_size(app_.window(), &width, &height);
	const float w = std::min(680.0f, static_cast<float>(width) - 32.0f);
	Rwidget_set_size(root_, w, -1.0f);
	Rwidget_set_max_size(list_, -1.0f, std::max(160.0f, std::min(460.0f, static_cast<float>(height) * 0.55f)));
	const float x = (static_cast<float>(width) - w) * 0.5f;
	const float y = std::max(16.0f, static_cast<float>(height) * 0.08f);
	if (open_) return;
	Rpopup_open(app_.window(), root_, x, y, &Palette::on_closed, this);
	if (drag_) drag_->reset(); // always where place() puts it: the middle of the window
	open_ = true;
}

bool Palette::is_open() const { return open_ && root_ != R_INVALID_ID && Rpopup_is_open(root_); }

void Palette::open(std::string_view prefix) {
	if (!build()) return;
	std::string text(prefix);
	// ">", ":" and "@" choose the mode, shown as a chip: deleting the query keeps it
	mode_ = Mode::Files;
	if (!text.empty()) {
		const Mode m = mode_of_prefix(text[0]);
		if (m != Mode::Files) {
			mode_ = m;
			text.erase(0, 1);
		}
	}
	// what is selected in the editor: the agent's actions on it come first
	selection_.clear();
	if (const Document* doc = app_.docs().current()) {
		TextRange range;
		if (doc->selection(range) && !doc->selected_text().empty()) {
			const int from = range.from.line + 1, to = std::max(from, range.to.line + (range.to.column > 0 ? 1 : 0));
			selection_ = to > from ? std::format("{}, lines {}\xE2\x80\x93{}", doc->name(), from, to) : std::format("{}, line {}", doc->name(), from);
		}
	}
	show_mode();
	setting_text_ = true;
	Rtext_input_set_text(input_, text.c_str());
	setting_text_ = false;
	selected_ = 0;
	place();
	Rwidget_focus(input_);
	update();
}

void Palette::close() {
	if (root_ != R_INVALID_ID && Rpopup_is_open(root_)) Rpopup_close(root_, 0);
	open_ = false;
	++generation_; // drop pending file results
	if (Document* doc = app_.docs().current()) doc->focus();
}

void Palette::on_closed(Rid, int, void* user_data) {
	auto* self = static_cast<Palette*>(user_data);
	self->open_ = false;
	++self->generation_;
}

// ---------------------------------------------------------------------------
//  Results
// ---------------------------------------------------------------------------

std::string Palette::query_text() const {
	const char* text = input_ == R_INVALID_ID ? nullptr : Rtext_input_get_text(input_);
	return text ? text : "";
}

Palette::Mode Palette::mode_of_prefix(char c) {
	if (c == '>') return Mode::Commands;
	if (c == ':') return Mode::Line;
	if (c == '@') return Mode::Symbols;
	return Mode::Files;
}

Palette::Mode Palette::mode_of(const std::string&) const { return mode_; }

void Palette::show_scope() {
	const std::string chip = app_.workspace().search_scope().chip_text();
	set_visible(scope_box_, mode_ == Mode::Files && !chip.empty());
	if (!chip.empty()) set_text(scope_label_, chip);
}

void Palette::show_mode() {
	static const char* const names[] = { "", "Commands", "Go to Line", "Symbols" };
	show_scope();
	const bool shown = mode_ != Mode::Files;
	set_visible(mode_box_, shown);
	if (shown) set_text(mode_label_, names[static_cast<int>(mode_)]);
	if (input_ != R_INVALID_ID) {
		const char* hint = mode_ == Mode::Commands ? "Type a command (Backspace on empty: files)"
			: mode_ == Mode::Line ? "Line number (:line or line:column)"
			: mode_ == Mode::Symbols ? "Symbol in this file"
			: "Search files and commands";
		Rwidget_set_attribute(input_, "Placeholder", hint);
	}
}

void Palette::update() {
	const std::string text = query_text();
	switch (mode_) {
	case Mode::Files: update_files(text); break;
	case Mode::Commands: update_commands(text); break;
	case Mode::Line: update_line(text); break;
	case Mode::Symbols: update_symbols(text); break;
	}
}

void Palette::update_files(const std::string& raw_query) {
	profile::Scope ui_time("palette.files (UI)");
	set_text(title_, "Recent files priority");
	const Workspace& ws = app_.workspace();
	// both "Search" checkboxes of the explorer off: say so rather than "No match"
	set_text(empty_, ws.searches_anything() ? "No match" : Workspace::kNothingSearched);
	const auto& index = ws.files();
	// the worker reads a copy: the index may be replaced by a rescan meanwhile
	if (!snapshot_ || snapshot_source_ != static_cast<const void*>(index.data()) || snapshot_count_ != index.size()) {
		auto paths = std::make_shared<std::vector<std::string>>();
		paths->reserve(index.size());
		for (const IndexEntry* e : index) paths->push_back(e->path);
		auto snap = std::make_shared<FileSnapshot>();
		snap->paths = std::move(paths);
		snap->roots = ws.roots();
		snapshot_ = std::move(snap);
		snapshot_source_ = index.data();
		snapshot_count_ = index.size();
	}
	{
		// recents change often and are small: refreshed every time (the paths are shared, not copied)
		auto snap = std::make_shared<FileSnapshot>();
		snap->paths = snapshot_->paths;
		snap->roots = snapshot_->roots;
		int rank = 0;
		for (const std::string& r : ws.recents()) {
			const std::string rel = ws.relative(r);
			if (rel != files::generic(r)) snap->recent.emplace(rel, rank++);
		}
		snapshot_ = std::move(snap);
	}
	// fzf's extended search (core/fuzzy): space-separated terms all match, 'exact ^prefix suffix$ !not
	const std::string query = raw_query;
	std::string active;
	if (const Document* doc = app_.docs().current(); doc && !doc->untitled()) active = ws.relative(doc->path());

	const int generation = ++generation_;
	latest_->store(generation);
	run_async([this, generation, latest = latest_, snap = snapshot_, query, active] {
		profile::Scope match_time("palette.match (worker)");
		const std::vector<std::string>& paths = *snap->paths;
		// a newer keystroke makes this search useless: it stops (checked every few thousand paths)
		auto stale = [&] { return latest->load(std::memory_order_relaxed) != generation; };
		// fzf's path scheme: a word start after '/' counts the most, ties go to the match nearer the
		// file name, then to the shorter path
		const fuzzy::Pattern pattern(query, fuzzy::Scheme::Path);
		std::vector<fuzzy::Hit> hits;
		if (pattern.empty()) {
			// recents first, then the index order
			hits.reserve(paths.size());
			for (uint32_t i = 0; i < paths.size(); ++i) {
				const auto it = snap->recent.find(paths[i]);
				hits.push_back({ it == snap->recent.end() ? 0 : 1000 - it->second, 0, 0, i });
			}
		} else {
			hits.reserve(1024);
			for (uint32_t i = 0; i < paths.size(); ++i) {
				if ((i & 4095) == 0 && stale()) return;
				std::optional<fuzzy::Hit> hit = pattern.hit(paths[i], i);
				if (!hit) continue;
				// a recent file comes up among matches of about the same quality (~2 word starts)
				if (const auto it = snap->recent.find(paths[i]); it != snap->recent.end()) hit->score += std::max(0, 32 - it->second * 2);
				hits.push_back(*hit);
			}
		}
		const size_t total = hits.size();
		fuzzy::keep_best(hits, kMaxRows);
		const size_t keep = hits.size();
		std::vector<Item> items;
		items.reserve(keep);
		for (size_t k = 0; k < keep; ++k) {
			const std::string& path = paths[hits[k].index];
			const size_t slash = path.rfind('/');
			Item item;
			item.name = slash == std::string::npos ? path : path.substr(slash + 1);
			item.detail = slash == std::string::npos ? "./" : path.substr(0, slash + 1);
			item.target = path;
			item.lang = extension_chip(item.name);
			item.icon = "code";
			item.active = path == active;
			if (!pattern.empty()) {
				// the characters of the path's match that fall in the file name
				std::vector<int> positions;
				const int name_at = slash == std::string::npos ? 0 : static_cast<int>(slash + 1);
				if (pattern.score(path, &positions)) {
					for (int p : positions) {
						if (p >= name_at) item.matched.push_back(p - name_at);
					}
				}
			}
			std::error_code error;
			const fs::path absolute = snap->roots.absolute(path);
			const auto size = fs::file_size(absolute, error);
			const auto time = fs::last_write_time(absolute, error);
			if (!error) item.meta = human_size(size) + "    " + human_age(time);
			items.push_back(std::move(item));
		}
		post_ui([this, generation, query, items = std::move(items), total]() mutable {
			if (generation != generation_ || !open_) return;
			items_ = selection_actions(query);
			total_ = total + items_.size();
			std::vector<Item> commands = command_matches(query, 5);
			const size_t room = static_cast<size_t>(kMaxRows) - std::min<size_t>(kMaxRows, items_.size() + commands.size());
			for (size_t i = 0; i < items.size() && i < room; ++i) items_.push_back(std::move(items[i]));
			total_ += commands.size();
			for (Item& c : commands) items_.push_back(std::move(c));
			selected_ = std::clamp(selected_, 0, std::max(0, static_cast<int>(items_.size()) - 1));
			show_items();
		});
	});
}

std::vector<Palette::Item> Palette::selection_actions(const std::string& query) const {
	std::vector<Item> out;
	if (selection_.empty()) return out;
	static constexpr std::pair<const char*, const char*> kActions[] = { { "ai.ask_selection", "sparkle" }, { "ai.explain", "info" }, { "ai.refactor", "braces" }, { "ai.add_context", "plus" } };
	const fuzzy::Pattern pattern(query);
	for (const auto& [id, icon] : kActions) {
		const Command* c = app_.commands().find(id);
		if (!c) continue;
		Item item;
		if (!pattern.hit(c->title, 0, &item.matched)) continue;
		if (pattern.empty()) item.matched.clear();
		item.name = c->title;
		item.detail = selection_;
		item.meta = CommandRegistry::display_all(*c);
		item.icon = icon;
		item.command = id;
		out.push_back(std::move(item));
	}
	return out;
}

std::vector<Palette::Item> Palette::command_matches(const std::string& query, size_t most) const {
	std::vector<Item> out;
	if (query.size() < 2) return out;
	struct Hit {
		fuzzy::Hit hit;
		const Command* command;
		std::vector<int> positions;
	};
	std::vector<Hit> hits;
	const fuzzy::Pattern pattern(query);
	for (const auto& command : app_.commands().all()) {
		if (command->title.empty() || (command->available && !command->available()) || !CommandRegistry::blocked(command->id).empty()) continue;
		if (!selection_.empty() && (command->id == "ai.ask_selection" || command->id == "ai.explain" || command->id == "ai.refactor" || command->id == "ai.add_context")) continue;
		std::vector<int> positions;
		if (const auto hit = pattern.hit(command->title, static_cast<uint32_t>(hits.size()), &positions)) hits.push_back({ *hit, command.get(), std::move(positions) });
	}
	std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return fuzzy::better(a.hit, b.hit); });
	for (size_t i = 0; i < hits.size() && i < most; ++i) {
		Item item;
		item.name = hits[i].command->title;
		item.matched = std::move(hits[i].positions);
		item.detail = "Command";
		item.meta = CommandRegistry::display_all(*hits[i].command);
		item.icon = "command";
		item.command = hits[i].command->id;
		out.push_back(std::move(item));
	}
	return out;
}

void Palette::update_commands(const std::string& query) {
	set_text(title_, "Commands");
	set_text(empty_, "No match");
	struct Hit {
		fuzzy::Hit hit;
		const Command* command;
		std::vector<int> positions;
	};
	std::vector<Hit> hits;
	const fuzzy::Pattern pattern(query);
	for (const auto& command : app_.commands().all()) {
		if (command->title.empty() || (command->available && !command->available())) continue;
		std::vector<int> positions;
		const std::optional<fuzzy::Hit> hit = pattern.hit(command->title, static_cast<uint32_t>(hits.size()), &positions);
		if (!hit) continue;
		hits.push_back({ *hit, command.get(), std::move(positions) });
	}
	if (!pattern.empty()) {
		std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return fuzzy::better(a.hit, b.hit); });
	} else {
		std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.command->title < b.command->title; });
	}
	total_ = hits.size();
	items_.clear();
	for (size_t i = 0; i < hits.size() && i < kMaxRows; ++i) {
		Item item;
		item.name = hits[i].command->title;
		item.matched = std::move(hits[i].positions);
		item.detail = hits[i].command->id;
		item.meta = CommandRegistry::display_all(*hits[i].command);
		// held back on a remote workspace: says why (running it says so too)
		if (const std::string reason = CommandRegistry::blocked(hits[i].command->id); !reason.empty()) item.detail = reason;
		item.icon = "command";
		item.target = hits[i].command->id;
		items_.push_back(std::move(item));
	}
	selected_ = std::clamp(selected_, 0, std::max(0, static_cast<int>(items_.size()) - 1));
	show_items();
}

void Palette::update_line(const std::string& query) {
	set_text(title_, "Go to line");
	set_text(empty_, "No match");
	items_.clear();
	Document* doc = app_.docs().current();
	if (doc) {
		const int count = doc->line_count();
		int line = 0, column = 0;
		const bool given = std::sscanf(query.c_str(), "%d:%d", &line, &column) >= 1;
		Item item;
		if (given) {
			line = std::clamp(line, 1, std::max(1, count));
			item.name = column > 0 ? std::format("Go to line {}, column {}", line, column) : std::format("Go to line {}", line);
			item.line = line - 1;
			item.target = std::to_string(std::max(0, column - 1));
		} else {
			item.name = std::format("Type a line number between 1 and {}", count);
		}
		item.detail = doc->name();
		item.meta = std::format("{} lines", count);
		item.icon = "code";
		items_.push_back(std::move(item));
	}
	total_ = items_.size();
	selected_ = 0;
	show_items();
}

void Palette::update_symbols(const std::string& query) {
	set_text(title_, "Symbols in file");
	set_text(empty_, "No match");
	items_.clear();
	struct Hit {
		fuzzy::Hit hit;
		const Symbol* symbol;
		std::vector<int> positions;
	};
	std::vector<Hit> hits;
	const auto& symbols = app_.outline().symbols();
	const fuzzy::Pattern pattern(query);
	for (const Symbol& s : symbols) {
		std::vector<int> positions;
		// the file's order when nothing is typed (the empty pattern keeps it)
		if (const auto hit = pattern.hit(s.name, static_cast<uint32_t>(hits.size()), &positions)) hits.push_back({ *hit, &s, std::move(positions) });
	}
	std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return fuzzy::better(a.hit, b.hit); });
	total_ = hits.size();
	for (size_t i = 0; i < hits.size() && i < kMaxRows; ++i) {
		Item item;
		item.name = hits[i].symbol->name;
		item.matched = std::move(hits[i].positions);
		item.detail = hits[i].symbol->detail;
		item.lang = symbol_letter(hits[i].symbol->kind);
		item.meta = std::format("Ln {}", hits[i].symbol->line + 1);
		item.icon = "outline";
		item.line = hits[i].symbol->line;
		items_.push_back(std::move(item));
	}
	selected_ = std::clamp(selected_, 0, std::max(0, static_cast<int>(items_.size()) - 1));
	show_items();
}

void Palette::fill_row(const Row& row, const Item& item, bool selected) {
	set_visible(row.box, true);
	Rimage_set_texture(row.icon, app_.icons().get(item.icon));
	// a file: its kind as a colored word in the tile (macOS explorer), else the icon
	const FileKind kind = mode_ == Mode::Files && !item.target.empty() ? file_kind(item.name) : FileKind{};
	set_visible(row.icon, kind.word == nullptr);
	set_visible(row.kind, kind.word != nullptr);
	if (kind.word) {
		set_text(row.kind, kind.word);
		const uint32_t c = file_kind_rgb(kind);
		Rwidget_set_color(row.kind, R_COLOR_TEXT, static_cast<float>((c >> 16) & 0xFF) / 255.0f, static_cast<float>((c >> 8) & 0xFF) / 255.0f,
			static_cast<float>(c & 0xFF) / 255.0f, 1.0f);
	}
	set_text(row.name, highlighted(item.name, item.matched));
	set_text(row.path, item.detail);
	set_visible(row.path, !item.detail.empty());
	set_text(row.meta, item.meta);
	set_visible(row.meta, !item.meta.empty() && !item.active);
	set_visible(row.active, item.active);
	set_text(row.lang, item.lang);
	set_visible(row.lang_box, !item.lang.empty());
	// git letter: repository status first, then unsaved edits of open files
	char status = 0;
	if (!item.target.empty() && item.line < 0) {
		status = app_.explorer().git_status_of(item.target);
		if (!status) {
			if (const Document* doc = app_.docs().find_path(app_.workspace().absolute(item.target))) status = doc->modified() ? 'M' : 0;
		}
	}
	set_text(row.badge, status ? std::string(1, status) : std::string());
	set_visible(row.badge_box, status != 0);
	Rwidget_set_attribute(row.box, "Class", selected ? "palrow-active" : "palrow");
}

void Palette::show_items() {
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (i < items_.size()) fill_row(rows_[i], items_[i], static_cast<int>(i) == selected_);
		else set_visible(rows_[i].box, false);
	}
	set_visible(empty_, items_.empty());
	set_visible(list_, !items_.empty());
	set_text(count_, std::format("{} {}", total_, total_ == 1 ? "result" : "results"));
	if (!items_.empty()) Rwidget_scroll_into_view(rows_[static_cast<size_t>(selected_)].box);
}

void Palette::select(int index) {
	if (items_.empty()) return;
	index = std::clamp(index, 0, static_cast<int>(items_.size()) - 1);
	if (index == selected_) return;
	const int previous = selected_;
	selected_ = index;
	fill_row(rows_[static_cast<size_t>(previous)], items_[static_cast<size_t>(previous)], false);
	fill_row(rows_[static_cast<size_t>(selected_)], items_[static_cast<size_t>(selected_)], true);
	Rwidget_scroll_into_view(rows_[static_cast<size_t>(selected_)].box);
}

void Palette::accept(bool keep_open) {
	if (selected_ < 0 || selected_ >= static_cast<int>(items_.size())) return;
	const Item item = items_[static_cast<size_t>(selected_)];
	const Mode mode = mode_of(query_text());
	if (!item.command.empty()) {
		close();
		app_.commands().run(item.command);
		return;
	}
	switch (mode) {
	case Mode::Files:
		if (!keep_open) close();
		app_.docs().open(app_.workspace().absolute(item.target));
		break;
	case Mode::Commands:
		close();
		app_.commands().run(item.target);
		return;
	case Mode::Line:
	case Mode::Symbols: {
		if (item.line < 0) return;
		Document* doc = app_.docs().current();
		if (!keep_open) close();
		if (!doc) return;
		app_.outline().jump_push();
		const int column = mode == Mode::Line ? std::atoi(item.target.c_str()) : 0;
		doc->set_cursor({ item.line, column });
		doc->scroll_to_line(item.line);
		if (!keep_open) doc->focus();
		break;
	}
	}
	if (keep_open) Rwidget_focus(input_);
}

// ---------------------------------------------------------------------------
//  Events
// ---------------------------------------------------------------------------

void Palette::on_changed(Rid, const char*, void* user_data) {
	auto* self = static_cast<Palette*>(user_data);
	if (!self->open_ || self->setting_text_) return;
	// ">", ":" or "@" typed first in the file search: that mode, as a chip
	if (self->mode_ == Mode::Files) {
		const std::string text = self->query_text();
		if (!text.empty() && mode_of_prefix(text[0]) != Mode::Files) {
			self->mode_ = mode_of_prefix(text[0]);
			++self->generation_; // a file search still running must not fill the list
			self->show_mode();
			self->setting_text_ = true;
			Rtext_input_set_text(self->input_, text.substr(1).c_str());
			self->setting_text_ = false;
		}
	}
	self->selected_ = 0;
	self->update();
}

int Palette::on_input_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<Palette*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
	switch (event->key) {
	case R_KEY_UP: self->select(self->selected_ - 1); return R_TRUE;
	case R_KEY_DOWN: self->select(self->selected_ + 1); return R_TRUE;
	case R_KEY_PAGE_UP: self->select(self->selected_ - 10); return R_TRUE;
	case R_KEY_PAGE_DOWN: self->select(self->selected_ + 10); return R_TRUE;
	case R_KEY_ENTER:
	case R_KEY_KP_ENTER: self->accept(false); return R_TRUE;
	case R_KEY_TAB: self->accept(true); return R_TRUE;
	case R_KEY_ESCAPE: self->close(); return R_TRUE;
	case R_KEY_BACKSPACE:
		// on an empty query: back from a mode to the file search
		if (self->mode_ != Mode::Files && self->query_text().empty()) {
			self->mode_ = Mode::Files;
			++self->generation_;
			self->show_mode();
			self->selected_ = 0;
			self->update();
			return R_TRUE;
		}
		return R_FALSE;
	default: return R_FALSE;
	}
}

int Palette::on_row_event(Rid row, const REvent* event, void* user_data) {
	auto* self = static_cast<Palette*>(user_data);
	if (event->type != R_EVENT_MOUSE_UP || event->button != R_MOUSE_LEFT) return R_FALSE;
	for (size_t i = 0; i < self->rows_.size() && i < self->items_.size(); ++i) {
		if (self->rows_[i].box == row) {
			self->select(static_cast<int>(i));
			self->accept(false);
			return R_TRUE;
		}
	}
	return R_FALSE;
}

void Palette::init() {
	auto& c = app_.commands();
	c.add("palette.files", "Find File", "Mod+P", [this] { open(""); });
	c.add("palette.quick", "Quick Switcher", "Mod+K", [this] { open(""); });
	c.add("palette.commands", "Command Palette", "Mod+Shift+P", [this] { open(">"); });
	c.add("palette.symbols", "Go to Symbol in File", "", [this] { open("@"); });
	c.add("palette.line", "Go to Line (palette)", "", [this] { open(":"); });
	// the scope changed (Clear in the chip, the explorer, the assistant): the chip and the matches again
	app_.workspace().on_scope_changed([this] {
		snapshot_.reset(); // files() was filtered again (it may keep its buffer and its size)
		if (!is_open()) return;
		show_scope();
		update();
	});
}

} // namespace ed
