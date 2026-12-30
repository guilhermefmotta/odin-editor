#include "app/theme_gallery.hpp"

#include "app/editor_app.hpp"
#include "app/layout.hpp"
#include "core/config.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/rich_list.hpp"
#include "core/theme_library.hpp"
#include "core/signals_sources.hpp"
#include "core/toml_edit.hpp"
#include "core/vscode_theme.hpp"
#include "core/zip_read.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

namespace ed {

namespace {

namespace vt = vscode_theme;

constexpr const char* kRegistry = "https://open-vsx.org";

fs::path cache_dir() { return files::config_dir() / "cache" / "vscode-themes"; }

std::string url_encode(std::string_view s) {
	std::string out;
	for (unsigned char c : s) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
		else out += std::format("%{:02X}", c);
	}
	return out;
}

// a file name made of the extension's id and version (letters, digits, - _ .)
std::string safe_name(std::string_view s) {
	std::string out;
	for (char c : s) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '_';
	return out;
}

std::string short_count(long long n) {
	if (n >= 1000000) return std::format("{:.1f}M", static_cast<double>(n) / 1e6);
	if (n >= 1000) return std::format("{}K", (n + 500) / 1000);
	return std::to_string(n);
}

// GET a URL with curl (blocking: workers only); `out_file` set: the body goes there
ProcessResult curl(const std::string& url, const fs::path& out_file = {}) {
	std::vector<std::string> argv = { "curl", "-sSfL", "--max-time", out_file.empty() ? "20" : "120", "-A", "odin-editor", "--proto", "=https" };
	if (!out_file.empty()) {
		argv.insert(argv.end(), { "--max-filesize", "60000000", "-o", out_file.string() });
	}
	argv.push_back(url);
	return Process::run(argv, files::config_dir());
}

// an extension's themes read from its .vsix: package.json, each theme converted
struct Read {
	std::string error, license, publisher, display;
	std::vector<std::pair<vt::Contributed, std::pair<theme_xml::Palette, std::string>>> themes;
};

Read read_vsix(const std::string& data, const std::string& source) {
	Read r;
	zip::Archive archive;
	if (!archive.open(data)) {
		r.error = "not a .vsix (zip) file";
		return r;
	}
	const vt::Loader loader = [&archive](const std::string& p) { return archive.read("extension/" + p, 16u << 20); };
	const auto pkg = loader("package.json");
	const auto nls = loader("package.nls.json");
	const auto ext = pkg ? vt::read_extension(*pkg, nls ? *nls : std::string()) : std::nullopt;
	if (!ext) {
		r.error = "no extension/package.json";
		return r;
	}
	r.license = ext->license;
	if (r.license.starts_with("SEE LICENSE")) {
		// the license file's first words ("MIT License", "Apache License")
		for (const auto& e : archive.entries()) {
			std::string lower = e.name;
			for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (!lower.starts_with("extension/licen")) continue;
			if (const auto text = archive.read(e, 1u << 20)) {
				if (text->find("Permission is hereby granted, free of charge") != std::string::npos) r.license = "MIT";
				else if (text->find("Apache License") != std::string::npos) r.license = "Apache-2.0";
				else r.license = "see " + e.name.substr(10);
			}
			break;
		}
	}
	r.publisher = ext->publisher;
	r.display = ext->display_name.empty() ? ext->name : ext->display_name;
	if (ext->themes.empty()) r.error = "this extension has no color theme";
	for (const vt::Contributed& c : ext->themes) {
		std::string error;
		theme_xml::Palette palette;
		const auto text = loader(c.path);
		if (!text) error = "missing " + c.path;
		else if (const auto theme = vt::load(*text, c.path, loader, &error)) {
			vt::Meta meta;
			meta.title = c.label;
			meta.author = ext->publisher;
			meta.license = r.license;
			meta.source = source;
			meta.ui_theme = c.ui_theme;
			palette = vt::convert(*theme, meta);
		}
		r.themes.push_back({ c, { std::move(palette), std::move(error) } });
	}
	return r;
}

// one theme file on its own (.json / .tmTheme): its includes beside it
Read read_theme_file(const fs::path& path) {
	Read r;
	std::string text;
	if (!files::read(path, text)) {
		r.error = "cannot read " + files::generic(path);
		return r;
	}
	const fs::path dir = path.parent_path();
	const vt::Loader loader = [dir](const std::string& p) -> std::optional<std::string> {
		std::string out;
		if (!files::read(dir / p, out)) return std::nullopt;
		return out;
	};
	std::string error;
	const auto theme = vt::load(text, files::generic(path.filename()), loader, &error);
	vt::Contributed c;
	c.path = files::generic(path.filename());
	theme_xml::Palette palette;
	if (theme) {
		std::string stem = path.stem().string();
		if (stem.ends_with("-color-theme")) stem.resize(stem.size() - 12);
		c.label = theme->name.empty() ? stem : theme->name;
		vt::Meta meta;
		meta.title = c.label;
		meta.source = files::generic(path);
		// a theme file may name its author ("author": "...", Material Palenight's)
		if (const auto j = vt::parse_jsonc(text)) {
			if ((*j)["author"].is_string()) meta.author = (*j)["author"].as_string();
			else meta.author = (*j)["author"]["name"].as_string();
		}
		r.publisher = meta.author;
		palette = vt::convert(*theme, meta);
	}
	r.display = c.label.empty() ? files::generic(path.filename()) : c.label;
	r.themes.push_back({ c, { std::move(palette), std::move(error) } });
	return r;
}

// the C++ sample of a preview card: (text, syntax key; "" the text color)
struct Token {
	const char* text;
	const char* key;
};
const std::vector<std::vector<Token>>& sample() {
	static const std::vector<std::vector<Token>> lines = {
		{ { "#include ", "Directive" }, { "<vector>", "String" } },
		{ { "namespace ", "Keyword" }, { "shop", "Namespace" }, { " {", "Punctuation" } },
		{ { "// the total of an order", "Comment" } },
		{ { "double ", "Type" }, { "total", "Function" }, { "(", "Punctuation" }, { "const ", "Keyword" }, { "Order", "Type" }, { "& ", "Punctuation" }, { "order", "Parameter" }, { ") {", "Punctuation" } },
		{ { "  auto ", "Keyword" }, { "sum ", "Variable" }, { "= ", "Punctuation" }, { "order", "Parameter" }, { ".", "Punctuation" }, { "price", "Property" }, { " * ", "Punctuation" }, { "1.25", "Number" }, { ";", "Punctuation" } },
		{ { "  return ", "Keyword" }, { "round", "Function" }, { "(", "Punctuation" }, { "sum", "Variable" }, { ", ", "Punctuation" }, { "true", "Constant" }, { ");", "Punctuation" } },
		{ { "}", "Punctuation" } },
	};
	return lines;
}

struct Rgba {
	float r = 0, g = 0, b = 0, a = 1;
};
Rgba rgba(const std::string& hex) {
	const auto c = vt::parse_color(hex);
	return c ? Rgba{ c->r, c->g, c->b, c->a } : Rgba{ 1, 0, 1, 1 };
}
Rgba theme_color(RColorRole role) {
	Rgba c;
	Rtheme_get_color(role, &c.r, &c.g, &c.b, &c.a);
	return c;
}
void rect(RPainter* p, float x, float y, float w, float h, float radius, Rgba c) { Rdraw_rect(p, x, y, w, h, radius, c.r, c.g, c.b, c.a); }
void text(RPainter* p, Rid font, float size, float x, float y, const std::string& s, Rgba c) { Rdraw_text(p, font, size, x, y, s.c_str(), c.r, c.g, c.b, c.a); }
float measure(Rid font, float size, const std::string& s) {
	float w = 0, h = 0;
	Rfont_measure_text(font, size, s.c_str(), &w, &h);
	return w;
}
std::string syntax_color(const theme_xml::Palette& p, const char* key) {
	if (!key || !*key) return p.text;
	for (const auto& [k, v] : p.syntax)
		if (k == key) return v;
	return p.text;
}

constexpr float kCardH = 204.0f, kHeaderH = 30.0f, kGap = 12.0f;

} // namespace

ThemeGallery::ThemeGallery(EditorApp& app) : Module(app) {}
ThemeGallery::~ThemeGallery() { *alive_ = false; }

void ThemeGallery::init() {
	CommandRegistry& c = app_.commands();
	c.add("appearance.browse_themes", "Appearance: Browse VS Code Themes\xE2\x80\xA6 (Open VSX)", "", [this] { open(); });
	c.add("appearance.import_theme", "Appearance: Import Theme File\xE2\x80\xA6 (.json, .tmTheme, .vsix)", "", [this] { import_file(); });
}

void ThemeGallery::shutdown() {
	*alive_ = false;
	search_timer_.cancel();
}

void ThemeGallery::set_status(const std::string& t) {
	if (status_ != R_INVALID_ID) set_text(status_, t);
}

bool ThemeGallery::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "VS Code Themes", "settings", "themes.content");
	modal_->set_size_policy("theme-gallery", 0.72f, 0.82f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "theme_gallery.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	search_ = find_widget(root_, "tg.search");
	status_ = find_widget(root_, "tg.status");
	title_ = find_widget(root_, "tg.title");
	meta_ = find_widget(root_, "tg.meta");
	note_ = find_widget(root_, "tg.note");
	system_ = find_widget(root_, "tg.system");
	install_all_ = find_widget(root_, "tg.installall");

	list_ = std::make_unique<RichList>();
	list_->set_empty_text("No theme extension found.");
	if (const Rid box = find_widget(root_, "tg.results"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_select = [this](int index) { select(index); };

	previews_ = Rwidget_create(R_WIDGET_CUSTOM);
	Rcustom_set_paint_callback(previews_, &ThemeGallery::paint_previews, this);
	Rwidget_set_event_callback(previews_, &ThemeGallery::preview_event, this);
	if (const Rid box = find_widget(root_, "tg.previews"); box != R_INVALID_ID) {
		Rwidget_add_child(box, previews_);
		Rslot_set_fill(previews_, 1.0f);
	}

	Rtext_input_set_changed_callback(search_, [](Rid, const char* t, void* user_data) {
		auto* self = static_cast<ThemeGallery*>(user_data);
		const std::string q = t ? t : "";
		self->search_timer_.start(0.4, false, [self, q] { self->search(q); });
	}, this);
	auto on_button = [](Rid b, void* user_data) {
		auto* self = static_cast<ThemeGallery*>(user_data);
		if (b == self->install_all_) self->install_all();
		else if (b == self->system_) self->system_pair();
		else self->import_file({}, self->from_settings_);
	};
	for (Rid b : { install_all_, system_, find_widget(root_, "tg.import") })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);
	modal_->on_open = [this] { Rwidget_focus(search_); };
	modal_->on_close = [this] {
		if (from_settings_) {
			from_settings_ = false;
			post_ui([this, alive = std::weak_ptr<bool>(alive_)] {
				if (const auto a = alive.lock(); a && *a) app_.layout().open_settings(1);
			});
		}
	};
	return true;
}

void ThemeGallery::open(const std::string& query, bool from_settings) {
	if (!build()) return;
	from_settings_ = from_settings;
	modal_->open();
	if (!query.empty() || results_.empty() || results_.front().local) {
		Rtext_input_set_text(search_, query.c_str());
		search_timer_.cancel();
		search(query);
	}
}

// ---------------------------------------------------------------------------
//  search, downloads
// ---------------------------------------------------------------------------

void ThemeGallery::search(const std::string& query) {
	query_ = query;
	const int generation = ++generation_;
	set_status(query.empty() ? "Loading the most downloaded themes\xE2\x80\xA6" : "Searching \xE2\x80\x9C" + query + "\xE2\x80\x9D\xE2\x80\xA6");
	const std::string url = std::string(kRegistry) + "/api/-/search?category=Themes&sortBy=downloadCount&sortOrder=desc&size=40&query=" + url_encode(query);
	run_async_slow([this, url, generation, alive = std::weak_ptr<bool>(alive_)] {
		const ProcessResult r = curl(url);
		post_ui([this, r, generation, alive] {
			if (const auto a = alive.lock(); !a || !*a || generation != generation_) return;
			const auto j = r.exit_code == 0 ? Json::parse(r.out) : std::nullopt;
			if (!j) {
				set_status(r.started ? "Open VSX did not answer (" + (r.err.empty() ? std::string("no network?") : r.err.substr(0, 120)) + ")"
									 : "curl is needed to reach Open VSX");
				return;
			}
			results_.clear();
			queue_.clear();
			for (const Json& e : (*j)["extensions"].items()) {
				if (e["deprecated"].as_bool()) continue;
				Result res;
				res.ns = e["namespace"].as_string();
				res.name = e["name"].as_string();
				res.display = e["displayName"].as_string_or(res.name);
				res.description = e["description"].as_string();
				res.version = e["version"].as_string();
				res.download = e["files"]["download"].as_string();
				res.downloads = static_cast<long long>(e["downloadCount"].as_number());
				res.url = std::string(kRegistry) + "/extension/" + res.ns + "/" + res.name;
				if (res.download.empty() || !res.download.starts_with("https://")) continue;
				results_.push_back(std::move(res));
			}
			const long long total = static_cast<long long>((*j)["totalSize"].as_number());
			set_status(results_.empty() ? "No theme extension found."
				: std::format("{} of {} theme extensions \xC2\xB7 most downloaded first \xC2\xB7 open-vsx.org", results_.size(), total));
			selected_ = -1;
			fill_list();
			// the first ones read ahead (their swatches in the list)
			for (size_t i = 0; i < results_.size() && i < 10; ++i) fetch(i, false);
			if (!results_.empty()) {
				list_->select(0, false);
				select(0);
			} else {
				show_selected();
			}
		});
	});
}

int ThemeGallery::find_result(const std::string& id) const {
	for (size_t i = 0; i < results_.size(); ++i)
		if (id_of(results_[i]) == id) return static_cast<int>(i);
	return -1;
}

void ThemeGallery::fetch(size_t index, bool front) {
	if (index >= results_.size()) return;
	Result& r = results_[index];
	if (r.local || r.state == Result::State::Ready || r.state == Result::State::Failed) return;
	const std::string id = id_of(r);
	queue_.erase(std::remove(queue_.begin(), queue_.end(), id), queue_.end());
	if (front) queue_.push_front(id);
	else queue_.push_back(id);
	pump();
}

void ThemeGallery::pump() {
	if (fetching_) return;
	while (!queue_.empty()) {
		const std::string id = queue_.front();
		queue_.pop_front();
		const int index = find_result(id);
		if (index < 0) continue;
		Result& r = results_[static_cast<size_t>(index)];
		if (r.state != Result::State::None) continue;
		r.state = Result::State::Loading;
		fetching_ = true;
		const std::string download = r.download, source = r.url, version = r.version;
		const fs::path cached = cache_dir() / (safe_name(id + "-" + version) + ".vsix");
		run_async_slow([this, id, download, source, cached, alive = std::weak_ptr<bool>(alive_)] {
			std::string data, error;
			if (!files::read(cached, data)) {
				std::error_code ec;
				fs::create_directories(cached.parent_path(), ec);
				const fs::path part = fs::path(cached.string() + ".part");
				const ProcessResult p = curl(download, part);
				if (p.exit_code == 0 && files::read(part, data)) fs::rename(part, cached, ec);
				else {
					fs::remove(part, ec);
					error = p.started ? "download failed" + (p.err.empty() ? std::string() : ": " + p.err.substr(0, 120)) : "curl is needed to download themes";
				}
			}
			Read read = error.empty() ? read_vsix(data, source) : Read{};
			if (!error.empty()) read.error = error;
			post_ui([this, id, read = std::move(read), alive]() mutable {
				if (const auto a = alive.lock(); !a || !*a) return;
				fetching_ = false;
				const int index = find_result(id);
				if (index >= 0) {
					Result& r = results_[static_cast<size_t>(index)];
					r.license = read.license;
					r.publisher = read.publisher;
					for (auto& [c, converted] : read.themes) {
						Variant v;
						v.label = c.label;
						v.ui_theme = c.ui_theme;
						v.palette = std::move(converted.first);
						v.error = std::move(converted.second);
						r.variants.push_back(std::move(v));
					}
					r.error = read.error;
					r.state = r.variants.empty() ? Result::State::Failed : Result::State::Ready;
					// an icon theme / product icon pack (same category on Open VSX): not listed, unless chosen
					if (r.variants.empty() && read.error == "this extension has no color theme" && index != selected_) {
						results_.erase(results_.begin() + index);
						if (selected_ > index) --selected_;
						fill_list();
						if (list_ && selected_ >= 0) list_->select(selected_, false);
						pump();
						return;
					}
					fill_list();
					if (index == selected_) show_selected();
					// a test's install waiting for it
					if (!pending_install_.empty() && pending_install_.starts_with(id)) {
						const std::string label = pending_install_.size() > id.size() + 1 ? pending_install_.substr(id.size() + 1) : std::string();
						pending_install_.clear();
						for (size_t v = 0; v < r.variants.size(); ++v)
							if (label.empty() || r.variants[v].label == label) {
								install(static_cast<size_t>(index), v, true);
								break;
							}
					}
				}
				pump();
			});
		});
		return;
	}
}

// ---------------------------------------------------------------------------
//  the list and the selected extension
// ---------------------------------------------------------------------------

void ThemeGallery::fill_list() {
	if (!list_) return;
	using T = RichList::Tone;
	std::vector<RichList::Row> rows;
	for (const Result& r : results_) {
		RichList::Row row;
		row.key = r.local ? r.local_path : id_of(r);
		row.line1.push_back({ .text = r.display, .fill = true, .bold = true });
		if (!r.local) row.line1.push_back({ .text = short_count(r.downloads) + " \xE2\x86\x93", .tone = T::Dim, .right = true, .tip = std::format("{} downloads", r.downloads) });
		row.line2.push_back({ .text = r.local ? std::string("this computer") : r.ns, .tone = T::Dim, .size = -1.0f });
		if (r.state == Result::State::Ready) {
			if (!r.license.empty()) row.line2.push_back({ .text = "\xC2\xB7 " + r.license, .tone = T::Dim, .size = -1.0f });
			row.line2.push_back({ .text = std::format("\xC2\xB7 {} theme{}", r.variants.size(), r.variants.size() == 1 ? "" : "s"), .tone = T::Dim, .size = -1.0f });
			// swatches of its first themes: canvas-independent colors (accent, keyword, string)
			for (size_t i = 0; i < r.variants.size() && i < 3; ++i) {
				const theme_xml::Palette& p = r.variants[i].palette;
				if (p.canvas.empty()) continue;
				for (const std::string& hex : { p.canvas, p.accent, syntax_color(p, "Keyword"), syntax_color(p, "String") }) {
					const auto c = vt::parse_color(hex);
					if (!c) continue;
					const uint32_t rgb = (static_cast<uint32_t>(std::lround(c->r * 255)) << 16) | (static_cast<uint32_t>(std::lround(c->g * 255)) << 8) |
						static_cast<uint32_t>(std::lround(c->b * 255));
					row.line2.push_back({ .text = "\xE2\x97\x8F", .right = true, .size = -1.0f, .rgb = rgb, .has_rgb = true });
				}
			}
		} else if (r.state == Result::State::Loading) {
			row.line2.push_back({ .text = "\xC2\xB7 reading\xE2\x80\xA6", .tone = T::Faint, .size = -1.0f });
		} else if (r.state == Result::State::Failed) {
			row.line2.push_back({ .text = "\xC2\xB7 " + r.error, .tone = T::DangerDim, .size = -1.0f });
		}
		rows.push_back(std::move(row));
	}
	list_->set_rows(std::move(rows));
}

void ThemeGallery::select(int index) {
	selected_ = index;
	scroll_ = 0.0f;
	if (index >= 0) fetch(static_cast<size_t>(index), true);
	show_selected();
}

std::string ThemeGallery::installed_name(const Result& r, const Variant& v) const {
	for (const themes::Info& i : themes::all()) {
		if (i.user && !r.local && i.extension == id_of(r) && i.label == v.label) return i.name;
		if (i.user && r.local && i.source == r.local_path && i.label == v.label) return i.name;
		// bundled with the editor: the same title
		if (!i.user && !v.palette.title.empty() && i.title == v.palette.title) return i.name;
	}
	return {};
}

void ThemeGallery::show_selected() {
	if (!root_) return;
	const Result* r = selected_ >= 0 && selected_ < static_cast<int>(results_.size()) ? &results_[static_cast<size_t>(selected_)] : nullptr;
	if (!r) {
		set_text(title_, results_.empty() ? "" : "Choose an extension");
		set_text(meta_, " ");
		set_text(note_, " ");
		Rwidget_set_enabled(system_, R_FALSE);
		Rwidget_set_enabled(install_all_, R_FALSE);
		Rwidget_invalidate(previews_);
		return;
	}
	set_text(title_, r->display);
	std::string meta;
	if (r->local) meta = r->local_path;
	else {
		meta = r->ns + " \xC2\xB7 v" + r->version + " \xC2\xB7 " + std::format("{} downloads", short_count(r->downloads));
		if (!r->license.empty()) meta += " \xC2\xB7 License: " + r->license;
		else if (r->state == Result::State::Ready) meta += " \xC2\xB7 License: not stated";
		if (!r->description.empty()) meta += "\n" + r->description;
	}
	set_text(meta_, meta);
	bool light = false, dark = false;
	size_t ok = 0;
	for (const Variant& v : r->variants) {
		if (!v.error.empty()) continue;
		++ok;
		(v.palette.dark ? dark : light) = true;
	}
	Rwidget_set_enabled(system_, light && dark ? R_TRUE : R_FALSE);
	Rwidget_set_enabled(install_all_, ok > 1 ? R_TRUE : R_FALSE);
	if (r->state == Result::State::Loading || r->state == Result::State::None) set_text(note_, "Reading the extension\xE2\x80\xA6");
	else if (r->state == Result::State::Failed) set_text(note_, r->error);
	else set_text(note_, std::format("{} theme{} \xC2\xB7 converted to Odin's shapes", ok, ok == 1 ? "" : "s"));
	Rwidget_invalidate(previews_);
}

// ---------------------------------------------------------------------------
//  installing, using
// ---------------------------------------------------------------------------

void ThemeGallery::use(const std::string& name) {
	Config& c = app_.config();
	c.theme = name;
	app_.use_theme(name);
	const fs::path path = Config::user_file();
	Config::write_default(c);
	std::string text;
	files::read(path, text);
	text = toml_edit::set(std::move(text), "", "theme", toml_edit::quote(name));
	text = toml_edit::set(std::move(text), "", "appearance", "2");
	files::write(path, text);
	signals_sources::config_written("", "theme", name);
	const std::string title = themes::title_of(name);
	app_.status("Theme: {}", title.empty() ? name : title);
	if (list_) Rwidget_invalidate(list_->widget());
	if (previews_ != R_INVALID_ID) Rwidget_invalidate(previews_);
}

void ThemeGallery::use_for_system(const std::string& light, const std::string& dark) {
	Config& c = app_.config();
	c.theme_light = light;
	c.theme_dark = dark;
	const fs::path path = Config::user_file();
	Config::write_default(c);
	std::string text;
	files::read(path, text);
	text = toml_edit::set(std::move(text), "", "theme_light", toml_edit::quote(light));
	text = toml_edit::set(std::move(text), "", "theme_dark", toml_edit::quote(dark));
	files::write(path, text);
	signals_sources::config_written("", "theme_light", light);
	signals_sources::config_written("", "theme_dark", dark);
	use("System");
	app_.status("System appearance: {} (light) / {} (dark)", themes::title_of(light), themes::title_of(dark));
}

void ThemeGallery::install(size_t result, size_t variant, bool and_use) {
	if (result >= results_.size() || variant >= results_[result].variants.size()) return;
	const Result& r = results_[result];
	const Variant& v = r.variants[variant];
	if (!v.error.empty()) return;
	if (const std::string name = installed_name(r, v); !name.empty()) {
		if (and_use) use(name);
		return;
	}
	themes::Origin origin;
	origin.author = r.publisher.empty() ? r.ns : r.publisher;
	origin.license = r.license;
	origin.source = r.local ? r.local_path : r.url;
	origin.extension = r.local ? std::string() : id_of(r);
	origin.version = r.version;
	origin.label = v.label;
	std::string error;
	const auto name = themes::install(v.palette, origin, &error);
	if (!name) {
		set_text(note_, "Could not install: " + error);
		return;
	}
	set_text(note_, "Installed " + v.palette.title + " \xC2\xB7 Settings \xE2\x80\xBA Appearance lists it");
	if (and_use) use(*name);
	Rwidget_invalidate(previews_);
}

void ThemeGallery::install_all() {
	if (selected_ < 0) return;
	const size_t s = static_cast<size_t>(selected_);
	for (size_t v = 0; v < results_[s].variants.size(); ++v) install(s, v, false);
	set_text(note_, std::format("Installed {} themes \xC2\xB7 pick one in Settings \xE2\x80\xBA Appearance", results_[s].variants.size()));
}

void ThemeGallery::system_pair() {
	if (selected_ < 0) return;
	const size_t s = static_cast<size_t>(selected_);
	int light = -1, dark = -1;
	for (size_t v = 0; v < results_[s].variants.size(); ++v) {
		const Variant& x = results_[s].variants[v];
		if (!x.error.empty()) continue;
		if (x.palette.dark && dark < 0) dark = static_cast<int>(v);
		if (!x.palette.dark && light < 0) light = static_cast<int>(v);
	}
	if (light < 0 || dark < 0) return;
	install(s, static_cast<size_t>(light), false);
	install(s, static_cast<size_t>(dark), false);
	const std::string l = installed_name(results_[s], results_[s].variants[static_cast<size_t>(light)]);
	const std::string d = installed_name(results_[s], results_[s].variants[static_cast<size_t>(dark)]);
	if (!l.empty() && !d.empty()) {
		use_for_system(l, d);
		set_text(note_, "System: " + themes::title_of(l) + " when light, " + themes::title_of(d) + " when dark");
	}
}

void ThemeGallery::import_file(const std::string& path_in, bool from_settings) {
	std::string path = path_in;
	if (path.empty()) {
		static const RFileFilter filter{ "VS Code themes", "*.json;*.vsix;*.tmTheme;*.jsonc" };
		RFileDialogDesc desc{};
		desc.parent = app_.window();
		desc.title = "Import a VS Code theme";
		desc.filters = &filter;
		desc.filter_count = 1;
		const crash::UiWait ui_wait;
		const char* chosen = Rfile_dialog_open(&desc);
		if (!chosen) return;
		path = chosen;
	}
	if (!build()) return;
	from_settings_ = from_settings || from_settings_;
	const fs::path file(path);
	Read read;
	if (file.extension() == ".vsix" || file.extension() == ".zip") {
		std::string data;
		if (!files::read(file, data)) read.error = "cannot read " + path;
		else read = read_vsix(data, files::generic(file));
	} else {
		read = read_theme_file(file);
	}
	Result r;
	r.local = true;
	r.local_path = files::generic(file);
	r.display = read.display.empty() ? files::generic(file.filename()) : read.display;
	r.ns = read.publisher;
	r.publisher = read.publisher;
	r.license = read.license;
	r.error = read.error;
	for (auto& [c, converted] : read.themes) {
		Variant v;
		v.label = c.label;
		v.ui_theme = c.ui_theme;
		v.palette = std::move(converted.first);
		v.error = std::move(converted.second);
		r.variants.push_back(std::move(v));
	}
	r.state = r.variants.empty() ? Result::State::Failed : Result::State::Ready;
	++generation_; // a search in flight does not replace it
	results_.clear();
	results_.push_back(std::move(r));
	fill_list();
	modal_->open();
	list_->select(0, false);
	select(0);
	set_status("Imported from this computer \xC2\xB7 search to browse Open VSX again");
}

// ---------------------------------------------------------------------------
//  the preview cards
// ---------------------------------------------------------------------------

void ThemeGallery::paint_previews(Rid widget, RPainter* painter, float width, float height, void* user_data) {
	auto* self = static_cast<ThemeGallery*>(user_data);
	self->hits_.clear();
	self->view_h_ = height;
	const Rid ui = Rfont_get_default();
	const Rid code = self->app_.code_font() != R_INVALID_ID ? self->app_.code_font() : Rfont_get_monospace();
	const Rgba app_text = theme_color(R_COLOR_TEXT), app_dim = theme_color(R_COLOR_TEXT_PLACEHOLDER), app_accent = theme_color(R_COLOR_ACCENT);
	const Rgba app_border = theme_color(R_COLOR_BORDER), app_on_accent = theme_color(R_COLOR_ACCENT_TEXT);
	const Result* r = self->selected_ >= 0 && self->selected_ < static_cast<int>(self->results_.size()) ? &self->results_[static_cast<size_t>(self->selected_)] : nullptr;
	if (!r || r->variants.empty()) {
		const std::string msg = !r ? std::string() : r->state == Result::State::Failed ? r->error : "Reading the extension\xE2\x80\xA6";
		text(painter, ui, 13.0f, 4.0f, 8.0f, msg, app_dim);
		self->content_h_ = 0;
		return;
	}
	const int cols = width >= 700.0f ? 2 : 1;
	const float card_w = (width - kGap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
	const size_t n = r->variants.size();
	const size_t rows = (n + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols);
	self->content_h_ = static_cast<float>(rows) * (kCardH + kGap);
	self->scroll_ = std::clamp(self->scroll_, 0.0f, std::max(0.0f, self->content_h_ - height));
	Rdraw_push_clip_rect(painter, 0, 0, width, height);
	for (size_t i = 0; i < n; ++i) {
		const Variant& v = r->variants[i];
		const float x = static_cast<float>(i % static_cast<size_t>(cols)) * (card_w + kGap);
		const float y = static_cast<float>(i / static_cast<size_t>(cols)) * (kCardH + kGap) - self->scroll_;
		if (y > height || y + kCardH < 0) continue;
		// the header, in the editor's own colors: title, light / dark, swatches, the button
		text(painter, ui, 13.0f, x + 2.0f, y + 6.0f, v.label, app_text);
		float hx = x + 2.0f + measure(ui, 13.0f, v.label) + 8.0f;
		if (!v.error.empty()) {
			text(painter, ui, 11.5f, hx, y + 8.0f, "cannot convert: " + v.error, theme_color(R_COLOR_DANGER));
			continue;
		}
		const theme_xml::Palette& p = v.palette;
		const std::string kind = p.dark ? "Dark" : "Light";
		const float kw = measure(ui, 10.5f, kind) + 12.0f;
		rect(painter, hx, y + 7.0f, kw, 17.0f, 8.5f, Rgba{ app_text.r, app_text.g, app_text.b, 0.08f });
		text(painter, ui, 10.5f, hx + 6.0f, y + 8.5f, kind, app_dim);
		hx += kw + 8.0f;
		for (const std::string& c : { p.accent, p.green, p.amber, p.red, p.secondary }) {
			const Rgba col = rgba(c);
			Rdraw_circle(painter, hx + 5.0f, y + 15.5f, 5.0f, col.r, col.g, col.b, 1.0f);
			hx += 13.0f;
		}
		const std::string installed = self->installed_name(*r, v);
		const bool in_use = !installed.empty() && (self->app_.config().theme == installed ||
			(self->app_.config().theme == "System" && (self->app_.config().theme_light == installed || self->app_.config().theme_dark == installed)));
		const std::string label = in_use ? "In Use" : installed.empty() ? "Install" : "Use";
		const float bw = measure(ui, 12.0f, label) + 22.0f, bx = x + card_w - bw, by = y + 3.0f;
		const bool hot = self->hover_ == static_cast<int>(i);
		if (in_use) {
			Rdraw_rect_outline(painter, bx, by, bw, 23.0f, 6.0f, 1.0f, app_border.r, app_border.g, app_border.b, 1.0f);
			text(painter, ui, 12.0f, bx + 11.0f, by + 4.0f, label, app_dim);
		} else if (installed.empty()) {
			rect(painter, bx, by, bw, 23.0f, 6.0f, hot ? Rgba{ app_accent.r * 0.9f, app_accent.g * 0.9f, app_accent.b * 0.9f, 1 } : app_accent);
			text(painter, ui, 12.0f, bx + 11.0f, by + 4.0f, label, app_on_accent);
		} else {
			rect(painter, bx, by, bw, 23.0f, 6.0f, Rgba{ app_accent.r, app_accent.g, app_accent.b, hot ? 0.22f : 0.14f });
			text(painter, ui, 12.0f, bx + 11.0f, by + 4.0f, label, app_accent);
		}
		if (!in_use) self->hits_.push_back({ bx, by, bx + bw, by + 23.0f, i, !installed.empty() });

		// the theme itself: a window with its sidebar, a tab, code in its syntax colors (its own colors)
		const float my = y + kHeaderH, mh = kCardH - kHeaderH - 2.0f;
		const Rgba window = rgba(p.window), canvas = rgba(p.canvas), sidebar = rgba(p.sidebar), strip = rgba(p.strip);
		const Rgba hair = p.dark ? Rgba{ 1, 1, 1, 0.10f } : rgba(p.hair);
		rect(painter, x, my, card_w, mh, 10.0f, window);
		Rdraw_rect_outline(painter, x, my, card_w, mh, 10.0f, 1.0f, hair.r, hair.g, hair.b, hair.a);
		Rdraw_push_clip_rect(painter, x + 1, my + 1, card_w - 2, mh - 2);
		// traffic lights, the tab strip
		for (int d = 0; d < 3; ++d) {
			static const Rgba lights[3] = { { 1.0f, 0.37f, 0.34f, 1 }, { 1.0f, 0.74f, 0.18f, 1 }, { 0.16f, 0.79f, 0.25f, 1 } };
			Rdraw_circle(painter, x + 12.0f + d * 13.0f, my + 11.0f, 4.0f, lights[d].r, lights[d].g, lights[d].b, 1.0f);
		}
		const float side_w = std::min(118.0f, card_w * 0.27f);
		rect(painter, x + side_w, my + 22.0f, card_w - side_w, mh - 22.0f, 0.0f, strip);
		rect(painter, x + side_w + 6.0f, my + 24.0f, 86.0f, 20.0f, 6.0f, canvas);
		const Rgba accent = rgba(p.accent);
		rect(painter, x + side_w + 6.0f, my + 42.0f, 86.0f, 2.0f, 1.0f, accent);
		text(painter, ui, 10.5f, x + side_w + 14.0f, my + 27.0f, "total.cpp", rgba(p.text));
		// the sidebar: a few files, one selected
		rect(painter, x, my + 22.0f, side_w, mh - 22.0f, 0.0f, sidebar);
		const char* files_shown[] = { "src", "total.cpp", "order.hpp", "README.md" };
		for (int f = 0; f < 4; ++f) {
			const float fy = my + 28.0f + f * 18.0f;
			if (f == 1) rect(painter, x + 5.0f, fy - 2.0f, side_w - 10.0f, 17.0f, 5.0f, rgba(p.row_selected));
			text(painter, ui, 10.5f, x + 12.0f + (f ? 8.0f : 0.0f), fy, files_shown[f],
				f == 1 ? (p.dark ? rgba(p.text) : accent) : f == 0 ? rgba(p.muted) : rgba(p.text));
		}
		// a status pill in the sidebar's foot
		rect(painter, x + 10.0f, my + mh - 24.0f, 56.0f, 16.0f, 8.0f, Rgba{ rgba(p.green).r, rgba(p.green).g, rgba(p.green).b, 0.16f });
		text(painter, ui, 9.5f, x + 17.0f, my + mh - 23.0f, "+12 \xE2\x88\x92" "3", rgba(p.green));
		// the editor: the sample, its selection on one word
		const float cx = x + side_w, cy = my + 44.0f;
		rect(painter, cx, cy, card_w - side_w, mh - 44.0f, 0.0f, canvas);
		const float fs = 11.0f, lh = 14.5f;
		float ly = cy + 6.0f;
		int line_no = 1;
		for (const auto& line : sample()) {
			text(painter, code, fs, cx + 6.0f, ly, std::to_string(line_no++), rgba(p.dim));
			float tx = cx + 24.0f;
			for (const Token& t : line) {
				const std::string s = t.text;
				const float w = measure(code, fs, s);
				if (line_no == 5 && std::string(t.key) == "Function") rect(painter, tx - 1.0f, ly - 1.0f, w + 2.0f, lh, 3.0f, rgba(p.selection));
				text(painter, code, fs, tx, ly, s, rgba(syntax_color(p, t.key)));
				tx += w;
			}
			ly += lh;
		}
		Rdraw_pop_clip_rect(painter);
	}
	Rdraw_pop_clip_rect(painter);
	(void)widget;
}

int ThemeGallery::preview_event(Rid widget, const REvent* e, void* user_data) {
	auto* self = static_cast<ThemeGallery*>(user_data);
	auto hit = [&](float x, float y) -> const Hit* {
		for (const Hit& h : self->hits_)
			if (x >= h.x0 && x <= h.x1 && y >= h.y0 && y <= h.y1) return &h;
		return nullptr;
	};
	switch (e->type) {
	case R_EVENT_MOUSE_WHEEL:
		self->scroll_ = std::clamp(self->scroll_ - e->wheel_y * (e->wheel_precise ? 40.0f : 60.0f), 0.0f, std::max(0.0f, self->content_h_ - self->view_h_));
		Rwidget_invalidate(widget);
		return R_TRUE;
	case R_EVENT_MOUSE_MOVE: {
		const Hit* h = hit(e->local_x, e->local_y);
		const int hover = h ? static_cast<int>(h->variant) : -1;
		if (hover != self->hover_) {
			self->hover_ = hover;
			Rwidget_set_cursor(widget, h ? R_CURSOR_HAND : R_CURSOR_ARROW);
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	}
	case R_EVENT_MOUSE_DOWN:
		if (const Hit* h = hit(e->local_x, e->local_y); h && self->selected_ >= 0) {
			const size_t variant = h->variant;
			post_ui([self, variant, alive = std::weak_ptr<bool>(self->alive_)] {
				if (const auto a = alive.lock(); a && *a && self->selected_ >= 0) self->install(static_cast<size_t>(self->selected_), variant, true);
			});
			return R_TRUE;
		}
		return R_FALSE;
	default: return R_FALSE;
	}
}

// ---------------------------------------------------------------------------
//  tests
// ---------------------------------------------------------------------------

void ThemeGallery::test(const std::string& what) {
	if (what == "open" || what.starts_with("open:")) open(what.size() > 5 ? what.substr(5) : std::string());
	else if (what.starts_with("search:")) {
		open();
		Rtext_input_set_text(search_, what.substr(7).c_str());
		search_timer_.cancel();
		search(what.substr(7));
	} else if (what.starts_with("select:")) {
		const int n = std::atoi(what.c_str() + 7);
		if (list_ && n >= 0 && n < static_cast<int>(results_.size())) {
			list_->select(n, false);
			select(n);
		}
	} else if (what.starts_with("installsel:")) {
		if (selected_ >= 0) install(static_cast<size_t>(selected_), static_cast<size_t>(std::atoi(what.c_str() + 11)), true);
	} else if (what == "system") {
		system_pair();
	} else if (what.starts_with("import:")) {
		import_file(what.substr(7));
	} else if (what.starts_with("install:")) {
		// install:<ns.name>[/<label>]: that extension looked up, read, its theme installed and used
		const std::string spec = what.substr(8);
		const std::string id = spec.substr(0, spec.find('/'));
		if (!build()) return;
		modal_->open();
		pending_install_ = spec;
		if (const int i = find_result(id); i >= 0) {
			list_->select(i, false);
			select(i);
			if (results_[static_cast<size_t>(i)].state == Result::State::Ready) {
				pending_install_.clear();
				const std::string label = spec.size() > id.size() + 1 ? spec.substr(id.size() + 1) : std::string();
				for (size_t v = 0; v < results_[static_cast<size_t>(i)].variants.size(); ++v)
					if (label.empty() || results_[static_cast<size_t>(i)].variants[v].label == label) {
						install(static_cast<size_t>(i), v, true);
						break;
					}
			}
			return;
		}
		const size_t dot = id.find('.');
		if (dot == std::string::npos) return;
		const std::string url = std::string(kRegistry) + "/api/" + url_encode(id.substr(0, dot)) + "/" + url_encode(id.substr(dot + 1));
		run_async_slow([this, url, alive = std::weak_ptr<bool>(alive_)] {
			const ProcessResult r = curl(url);
			post_ui([this, r, alive] {
				if (const auto a = alive.lock(); !a || !*a) return;
				const auto e = r.exit_code == 0 ? Json::parse(r.out) : std::nullopt;
				if (!e || !(*e)["files"]["download"].is_string()) {
					std::fprintf(stderr, "themes:install: not found\n");
					return;
				}
				Result res;
				res.ns = (*e)["namespace"].as_string();
				res.name = (*e)["name"].as_string();
				res.display = (*e)["displayName"].as_string_or(res.name);
				res.description = (*e)["description"].as_string();
				res.version = (*e)["version"].as_string();
				res.download = (*e)["files"]["download"].as_string();
				res.downloads = static_cast<long long>((*e)["downloadCount"].as_number());
				res.url = std::string(kRegistry) + "/extension/" + res.ns + "/" + res.name;
				results_.insert(results_.begin(), std::move(res));
				fill_list();
				list_->select(0, false);
				select(0);
			});
		});
	} else if (what == "dump") {
		std::fprintf(stderr, "themes:dump results=%zu selected=%d query=\"%s\"\n", results_.size(), selected_, query_.c_str());
		for (const Result& r : results_) {
			std::fprintf(stderr, "themes:dump %s state=%d license=%s variants=%zu\n", r.local ? r.local_path.c_str() : id_of(r).c_str(),
				static_cast<int>(r.state), r.license.c_str(), r.variants.size());
			for (const Variant& v : r.variants)
				std::fprintf(stderr, "themes:dump   %s dark=%d accent=%s canvas=%s installed=%s\n", v.label.c_str(), v.palette.dark ? 1 : 0,
					v.palette.accent.c_str(), v.palette.canvas.c_str(), installed_name(r, v).c_str());
		}
		for (const themes::Info& i : themes::all())
			if (i.user) std::fprintf(stderr, "themes:dump user %s \"%s\" by %s (%s) %s\n", i.name.c_str(), i.title.c_str(), i.author.c_str(), i.license.c_str(), i.source.c_str());
	}
}

} // namespace ed
