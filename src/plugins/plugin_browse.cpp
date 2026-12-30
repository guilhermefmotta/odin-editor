#include "plugins/plugin_browse.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/modal_panel.hpp"
#include "core/rich_list.hpp"
#include "core/toast.hpp"
#include "core/toml_edit.hpp"
#include "plugins/plugin_manager.hpp"
#include "session/agent_protocol.hpp"
#include "session/chat_view.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>

namespace ed {

namespace {

namespace mp = plugins;
using Tone = RichList::Tone;

int64_t now_seconds() { return static_cast<int64_t>(std::time(nullptr)); }

std::string ago(int64_t when) {
	if (when <= 0) return "never";
	const int64_t s = std::max<int64_t>(0, now_seconds() - when);
	if (s < 60) return "just now";
	if (s < 3600) return std::format("{} min ago", s / 60);
	if (s < 86400) return std::format("{} h ago", s / 3600);
	return std::format("{} d ago", s / 86400);
}

std::string join(const std::vector<std::string>& items, const char* sep) {
	std::string out;
	for (const std::string& i : items) out += (out.empty() ? "" : sep) + i;
	return out;
}

// the index's host for the status line ("raw.githubusercontent.com", "a local file")
std::string where(const std::string& url) {
	if (url.starts_with("file://") || url.find("://") == std::string::npos) return "a local index";
	const size_t start = url.find("://") + 3;
	return url.substr(start, url.find('/', start) - start);
}

constexpr const char* kMid = " \xC2\xB7 ";

} // namespace

PluginBrowse::PluginBrowse(EditorApp& app) : Module(app) {}
PluginBrowse::~PluginBrowse() { *alive_ = false; }

void PluginBrowse::init() {
	app_.commands().add("plugins.browse", "Plugins: Browse Marketplace\xE2\x80\xA6", "", [this] { open(); });
	app_.commands().add("plugins.update_all", "Plugins: Update All", "", [this] {
		open();
		update_all();
	});
	// the kill switch at startup: only when plugins are installed (no request otherwise)
	reload_installed();
	if (!installed_.empty()) refresh(false);
}

void PluginBrowse::shutdown() {
	*alive_ = false;
	search_timer_.cancel();
}

std::string PluginBrowse::index_url() const {
	if (const char* env = std::getenv("ODIN_PLUGINS_INDEX"); env && *env) return env;
	std::string text;
	files::read(Config::user_file(), text);
	const std::string url = mp::index_setting(text);
	return url.empty() ? std::string(mp::kDefaultIndexUrl) : url;
}

std::vector<fs::path> PluginBrowse::workspace_roots() const {
	std::vector<fs::path> out;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) out.push_back(r.path);
	if (out.empty() && !app_.workspace().current_root().empty()) out.push_back(app_.workspace().current_root());
	return out;
}

// ---------------------------------------------------------------------------
//  the widgets
// ---------------------------------------------------------------------------

bool PluginBrowse::build(Rid parent) {
	if (root_ != R_INVALID_ID) {
		if (parent != R_INVALID_ID && Rwidget_get_parent(root_) != parent) {
			Rwidget_remove_child(Rwidget_get_parent(root_), root_);
			Rwidget_add_child(parent, root_);
			Rslot_set_fill(root_, 1.0f);
		}
		return true;
	}
	if (parent == R_INVALID_ID) {
		const Rid find = app_.widget("findwidget");
		const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
		if (overlay == R_INVALID_ID) return false;
		modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Plugins", "puzzle", "plugins.browse.content");
		modal_->set_size_policy("plugins-browse", 0.74f, 0.84f);
		modal_->set_subtitle("Browse");
		modal_->on_open = [this] { Rwidget_focus(search_); };
		parent = modal_->content();
	}
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "plugins_browse.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(parent, root_);
	Rslot_set_fill(root_, 1.0f);
	search_ = find_widget(root_, "pb.search");
	status_ = find_widget(root_, "pb.status");
	notice_ = find_widget(root_, "pb.notice");
	notice_text_ = find_widget(root_, "pb.notice.text");
	title_ = find_widget(root_, "pb.title");
	meta_ = find_widget(root_, "pb.meta");
	description_ = find_widget(root_, "pb.description");
	perms_ = find_widget(root_, "pb.perms");
	trust_ = find_widget(root_, "pb.trust");
	icon_ = find_widget(root_, "pb.icon");
	iconbox_ = find_widget(root_, "pb.iconbox");
	letters_ = find_widget(root_, "pb.letters");
	install_ = find_widget(root_, "pb.install");
	uninstall_ = find_widget(root_, "pb.uninstall");
	enable_ = find_widget(root_, "pb.enable");
	update_all_ = find_widget(root_, "pb.updateall");
	refresh_ = find_widget(root_, "pb.refresh");
	keywarn_ = find_widget(root_, "pb.keywarn");
	keywarn_text_ = find_widget(root_, "pb.keywarn.text");

	list_ = std::make_unique<RichList>();
	list_->set_grouped(true);
	list_->set_empty_text("No plugin found.");
	if (const Rid box = find_widget(root_, "pb.results"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_select = [this](int index) {
		const RichList::Row* row = index >= 0 && index < static_cast<int>(list_->size()) ? &list_->rows()[static_cast<size_t>(index)] : nullptr;
		if (row && !row->header) select(row->key);
	};

	readme_conv_ = std::make_unique<session::Conversation>();
	readme_view_ = std::make_unique<session::ChatView>(Rfont_get_default(), app_.code_font(), app_.config().font_size);
	readme_view_->set_conversation(readme_conv_.get());
	readme_view_->fold_steps = false;
	readme_view_->document = true;
	if (const Rid box = find_widget(root_, "pb.readme"); box != R_INVALID_ID) {
		Rwidget_add_child(box, readme_view_->widget());
		Rslot_set_fill(readme_view_->widget(), 1.0f);
	}

	Rtext_input_set_changed_callback(search_, [](Rid, const char* t, void* user_data) {
		auto* self = static_cast<PluginBrowse*>(user_data);
		const std::string q = t ? t : "";
		self->search_timer_.start(0.15, false, [self, q] {
			self->query_ = q;
			self->fill_list();
		});
	}, this);
	auto on_button = [](Rid b, void* user_data) {
		auto* self = static_cast<PluginBrowse*>(user_data);
		// after the click is over: the handlers rebuild what is shown
		post_ui([self, b, alive = std::weak_ptr<bool>(self->alive_)] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (b == self->install_) self->install_clicked();
			else if (b == self->uninstall_) self->uninstall(self->selected_);
			else if (b == self->enable_) {
				const auto it = self->installed_.find(self->selected_);
				if (it != self->installed_.end()) self->set_enabled(self->selected_, !it->second.enabled);
			} else if (b == self->update_all_) self->update_all();
			else if (b == self->refresh_) self->refresh(true);
			else if (b == find_widget(self->root_, "pb.keywarn.trust")) self->prepare_selected(true);
			else { // Cancel
				self->pending_ = Pending::None;
				self->show_selected();
			}
		});
	};
	for (const char* name : { "pb.install", "pb.uninstall", "pb.enable", "pb.updateall", "pb.refresh", "pb.keywarn.trust", "pb.keywarn.cancel" })
		if (const Rid b = find_widget(root_, name); b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);
	set_text(find_widget(root_, "pb.footer"),
		"Plugins come from the public index (" + where(index_url()) + ", the [plugins] index setting). Every package is checked before it is installed: "
		"its SHA-256 and its publisher's Ed25519 signature (the key is pinned the first time). Plugins are free.");
	return true;
}

bool PluginBrowse::mount(Rid parent) {
	if (parent == R_INVALID_ID || !build(parent)) return false;
	// what the box showed before (a "not connected" note)
	for (int i = 0; i < Rwidget_get_child_count(parent); ++i)
		if (const Rid child = Rwidget_get_child(parent, i); child != root_) set_visible(child, false);
	shown();
	return true;
}

// the view came up: the workspace's recommendations and the installed plugins as they are now
void PluginBrowse::shown() {
	recommended_ = mp::recommended_for(workspace_roots());
	reload_installed();
	set_notice(notice_text_value_); // one from before the view was built (the kill switch at startup)
	if (loading_) return;           // on_index() fills it
	if (!index_) {
		refresh(false);
		return;
	}
	show_status();
	fill_list();
	select_first();
}

void PluginBrowse::installed_changed() {
	reload_installed();
	if (root_ == R_INVALID_ID) return;
	show_status();
	fill_list();
	show_selected();
}

void PluginBrowse::open(const std::string& query) {
	if (open_host) open_host(); // the Plugins modal, on its Browse tab (it calls mount)
	if (!build(R_INVALID_ID)) return;
	if (modal_) modal_->open();
	if (!query.empty()) {
		Rtext_input_set_text(search_, query.c_str());
		query_ = query;
	}
	shown();
}

void PluginBrowse::set_status(const std::string& text) {
	if (status_ != R_INVALID_ID) set_text(status_, text);
}

void PluginBrowse::set_notice(const std::string& text) {
	notice_text_value_ = text;
	if (notice_ == R_INVALID_ID) return;
	set_visible(notice_, !text.empty());
	set_text(notice_text_, text.empty() ? " " : text);
}

void PluginBrowse::changed(const std::string& id) {
	if (on_changed) on_changed(id);
}

// ---------------------------------------------------------------------------
//  the index
// ---------------------------------------------------------------------------

void PluginBrowse::refresh(bool user) {
	if (loading_) return;
	loading_ = true;
	const std::string url = index_url();
	set_status("Fetching the index from " + where(url) + "\xE2\x80\xA6");
	const mp::MarketPaths paths = paths_;
	run_async_slow([this, url, paths, user, alive = std::weak_ptr<bool>(alive_)] {
		mp::LoadResult r = mp::load_index(url, mp::default_cache_dir(), mp::default_fetch, now_seconds());
		std::vector<mp::Revoked> killed;
		if (r.index) killed = mp::apply_kill_switch(*r.index, paths);
		post_ui([this, r = std::move(r), killed = std::move(killed), user, alive]() mutable {
			if (const auto a = alive.lock(); !a || !*a) return;
			on_index(std::move(r), std::move(killed), user);
		});
	});
}

void PluginBrowse::on_index(mp::LoadResult result, std::vector<mp::Revoked> killed, bool user) {
	loading_ = false;
	load_ = result;
	if (result.index) {
		// a new index: details of versions it no longer lists are read again
		index_ = std::move(result.index);
		for (auto it = details_.begin(); it != details_.end();) {
			const mp::IndexPlugin* p = index_->find(it->first);
			const mp::IndexVersion* v = p ? target_version(*p) : nullptr;
			if (!v || v->version != it->second.version || (user && it->second.state == Details::State::Failed && !it->second.prepared.key_changed)) it = details_.erase(it);
			else ++it;
		}
	}
	reload_installed();
	for (const mp::Revoked& k : killed) changed(k.id);
	if (!killed.empty()) {
		std::string names;
		for (const mp::Revoked& k : killed) {
			const mp::IndexPlugin* p = index_ ? index_->find(k.id) : nullptr;
			names += (names.empty() ? "" : ", ") + (p ? p->name : k.id) + " " + k.version;
		}
		const std::string text = std::format("Disabled by the index (kill switch): {}. {}", names, killed.front().reason);
		set_notice(text);
		app_.toast().show(Toast::Kind::Error, text, "Show", [this] { open(); }, 12.0);
		std::fprintf(stderr, "[plugins] kill switch: %s\n", text.c_str());
	}
	if (!updates_.empty() && !user && killed.empty() && (!modal_ || !modal_->visible()))
		app_.status("Plugins: {} update{} available", updates_.size(), updates_.size() == 1 ? "" : "s");
	if (root_ == R_INVALID_ID) return;
	show_status();
	fill_list();
	select_first();
}

// what the index has, where it is from and how old it is
void PluginBrowse::show_status() {
	std::string status;
	if (!index_) status = "The index could not be read: " + (load_.error.empty() ? std::string("unknown error") : load_.error);
	else {
		status = std::format("{} plugin{}", index_->plugins.size(), index_->plugins.size() == 1 ? "" : "s");
		if (!updates_.empty()) status += std::format("{}{} update{}", kMid, updates_.size(), updates_.size() == 1 ? "" : "s");
		status += std::string(kMid) + where(index_url());
		status += load_.offline ? std::string(kMid) + "offline, the copy of " + ago(load_.fetched_at) + " (" + load_.error + ")"
								: std::string(kMid) + "updated " + ago(load_.fetched_at);
	}
	set_status(status);
}

// the first plugin selected when none is (else the selected one drawn again)
void PluginBrowse::select_first() {
	if (!selected_.empty() || !list_) {
		show_selected();
		return;
	}
	for (const RichList::Row& row : list_->rows()) {
		if (row.header) continue;
		list_->select_key(row.key, false);
		select(row.key);
		return;
	}
}

void PluginBrowse::reload_installed() {
	installed_ = mp::installed_plugins(paths_);
	updates_.clear();
	if (index_) {
		std::map<std::string, std::string> from_index;
		for (const auto& [id, i] : installed_)
			if (i.source == "index" && i.revoked.empty()) from_index[id] = i.version;
		updates_ = mp::updates(*index_, from_index);
	}
	if (modal_) modal_->set_badge(updates_.empty() ? std::string() : std::format("{} update{}", updates_.size(), updates_.size() == 1 ? "" : "s"));
	if (update_all_ != R_INVALID_ID) {
		set_visible(update_all_, updates_.size() > 0);
		Rbutton_set_text(update_all_, updates_.size() > 1 ? std::format("Update All ({})", updates_.size()).c_str() : "Update All");
		Rwidget_set_enabled(update_all_, busy_ ? R_FALSE : R_TRUE);
	}
}

const mp::IndexPlugin* PluginBrowse::selected_plugin() const { return index_ ? index_->find(selected_) : nullptr; }

// what Install / Update would install: the newest compatible version (the installed one when none is newer)
const mp::IndexVersion* PluginBrowse::target_version(const mp::IndexPlugin& plugin) const {
	if (const mp::IndexVersion* best = mp::resolve(*index_, plugin)) return best;
	const auto it = installed_.find(plugin.id);
	return it != installed_.end() ? mp::find_version(plugin, it->second.version) : nullptr;
}

// ---------------------------------------------------------------------------
//  the list
// ---------------------------------------------------------------------------

void PluginBrowse::fill_list() {
	if (!list_) return;
	std::vector<RichList::Row> rows;
	if (!index_) {
		list_->set_rows({});
		return;
	}
	auto card = [&](const mp::IndexPlugin& p, bool recommended) {
		RichList::Row row;
		row.key = p.id;
		const auto icon = icons_.find(p.id);
		if (icon != icons_.end() && icon->second != R_INVALID_ID) row.line1.push_back({ .image = icon->second, .image_lines = 2.0f });
		else row.line1.push_back({ .text = p.name, .avatar = true });
		row.line1.push_back({ .text = p.name, .fill = true, .bold = true });
		const auto inst = installed_.find(p.id);
		const auto up = std::find_if(updates_.begin(), updates_.end(), [&](const mp::Update& u) { return u.id == p.id; });
		if (inst != installed_.end() && !inst->second.revoked.empty()) row.line1.push_back({ .text = "Revoked", .tone = Tone::Danger, .right = true, .chip = true, .size = -1.0f, .tip = inst->second.revoked });
		else if (up != updates_.end()) row.line1.push_back({ .text = "Update " + up->to, .tone = Tone::Accent, .right = true, .chip = true, .size = -1.0f });
		else if (inst != installed_.end() && !inst->second.enabled) row.line1.push_back({ .text = "Disabled", .tone = Tone::Warning, .right = true, .chip = true, .size = -1.0f });
		else if (inst != installed_.end()) row.line1.push_back({ .text = "Installed", .tone = Tone::Success, .right = true, .chip = true, .size = -1.0f });
		else if (!mp::resolve(*index_, p)) row.line1.push_back({ .text = "Needs a newer Odin", .tone = Tone::Faint, .right = true, .size = -1.0f });
		else if (recommended) row.line1.push_back({ .text = "Recommended", .tone = Tone::Info, .right = true, .chip = true, .size = -1.0f });
		if (icon != icons_.end() && icon->second != R_INVALID_ID) row.line2.push_back({ .image_lines = 2.0f, .image_space = true });
		else row.line2.push_back({ .text = " ", .width = 0.0f });
		std::string sub = p.publisher;
		if (!p.description.empty()) sub += kMid + p.description;
		row.line2.push_back({ .text = sub, .tone = Tone::Dim, .fill = true, .size = -1.0f });
		for (size_t t = 0; t < p.tags.size() && t < 2; ++t) row.line2.push_back({ .text = "#" + p.tags[t], .tone = Tone::Faint, .right = true, .size = -1.0f });
		if (icon == icons_.end()) load_icon(p);
		return row;
	};
	const std::vector<size_t> order = mp::search(*index_, query_);
	auto is_recommended = [&](const std::string& id) { return std::find(recommended_.begin(), recommended_.end(), id) != recommended_.end(); };
	std::vector<size_t> rec, rest;
	for (size_t i : order) (is_recommended(index_->plugins[i].id) ? rec : rest).push_back(i);
	if (!rec.empty()) {
		// in the order the project lists them when not searching
		if (query_.empty())
			std::stable_sort(rec.begin(), rec.end(), [&](size_t a, size_t b) {
				return std::find(recommended_.begin(), recommended_.end(), index_->plugins[a].id) < std::find(recommended_.begin(), recommended_.end(), index_->plugins[b].id);
			});
		RichList::Row header;
		header.key = "#recommended";
		header.header = true;
		header.line1.push_back({ .text = "Recommended for this workspace", .tone = Tone::Dim, .bold = true, .size = -1.0f });
		rows.push_back(std::move(header));
		for (size_t i : rec) rows.push_back(card(index_->plugins[i], true));
		if (!rest.empty()) {
			RichList::Row all;
			all.key = "#all";
			all.header = true;
			all.line1.push_back({ .text = query_.empty() ? "All plugins" : "More results", .tone = Tone::Dim, .bold = true, .size = -1.0f });
			rows.push_back(std::move(all));
		}
	}
	for (size_t i : rest) rows.push_back(card(index_->plugins[i], false));
	list_->set_rows(std::move(rows));
	if (!selected_.empty()) list_->select_key(selected_, false);
}

void PluginBrowse::load_icon(const mp::IndexPlugin& plugin) {
	if (plugin.icon.empty() || icon_loading_.count(plugin.id)) return;
	icon_loading_.insert(plugin.id);
	const std::string id = plugin.id, url = plugin.icon;
	const fs::path cached = paths_.packages.parent_path() / "plugin-icons" / (std::to_string(std::hash<std::string>{}(url)) + ".png");
	run_async_slow([this, id, url, cached, alive = std::weak_ptr<bool>(alive_)] {
		std::string bytes;
		if (!files::read(cached, bytes)) {
			mp::FetchRequest request;
			request.url = url;
			request.max_bytes = 1 << 20;
			request.timeout_seconds = 20;
			const mp::FetchResponse r = mp::default_fetch(request);
			if (r.ok()) {
				bytes = r.body;
				std::error_code ec;
				fs::create_directories(cached.parent_path(), ec);
				files::write(cached, bytes);
			}
		}
		int w = 0, h = 0;
		std::vector<uint8_t> pixels;
		if (uint8_t* rgba = bytes.empty() ? nullptr : Rimage_decode(bytes.data(), bytes.size(), &w, &h)) {
			if (w > 0 && h > 0 && w <= 1024 && h <= 1024) pixels.assign(rgba, rgba + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
			Rpixels_free(rgba);
		}
		post_ui([this, id, pixels = std::move(pixels), w, h, alive] {
			if (const auto a = alive.lock(); !a || !*a) return;
			Rid texture = R_INVALID_ID;
			if (!pixels.empty()) {
				texture = Rtexture_create_from_pixels(pixels.data(), w, h);
				if (texture != R_INVALID_ID) Rtexture_set_filter(texture, R_FILTER_LINEAR);
			}
			icons_[id] = texture;
			fill_list();
			if (id == selected_) show_selected();
		});
	});
}

// ---------------------------------------------------------------------------
//  the selected plugin
// ---------------------------------------------------------------------------

void PluginBrowse::select(const std::string& id) {
	if (id != selected_) pending_ = Pending::None;
	selected_ = id;
	show_selected();
	const auto d = details_.find(id);
	if (d == details_.end() || d->second.state == Details::State::None || (d->second.state == Details::State::Failed && !d->second.prepared.key_changed)) prepare_selected(false);
}

void PluginBrowse::prepare_selected(bool accept_key) {
	const mp::IndexPlugin* p = selected_plugin();
	const mp::IndexVersion* v = p ? target_version(*p) : nullptr;
	if (!p || !v) {
		show_selected();
		return;
	}
	Details& d = details_[p->id];
	if (d.state == Details::State::Loading) return;
	d.state = Details::State::Loading;
	d.version = v->version;
	if (accept_key) pending_ = Pending::None;
	show_selected();
	const mp::IndexPlugin plugin = *p;
	const mp::IndexVersion version = *v;
	const mp::MarketPaths paths = paths_;
	run_async_slow([this, plugin, version, paths, accept_key, alive = std::weak_ptr<bool>(alive_)] {
		mp::Prepared prepared = mp::prepare(plugin, version, mp::default_fetch, paths, accept_key);
		post_ui([this, id = plugin.id, prepared = std::move(prepared), accept_key, alive]() mutable {
			if (const auto a = alive.lock(); !a || !*a) return;
			Details& d = details_[id];
			const bool was_key = prepared.key_changed;
			d.prepared = std::move(prepared);
			d.state = d.prepared.ok ? Details::State::Ready : Details::State::Failed;
			if (id == selected_) {
				if (was_key) pending_ = Pending::KeyChange;
				show_selected();
				if (accept_key && d.prepared.ok) install(id); // the key accepted: on to the permissions
			}
		});
	});
}

void PluginBrowse::show_selected() {
	if (root_ == R_INVALID_ID) return;
	const mp::IndexPlugin* p = selected_plugin();
	set_visible(keywarn_, false);
	if (!p) {
		set_text(title_, index_ ? "Choose a plugin" : "Plugins");
		set_text(meta_, " ");
		set_text(description_, " ");
		set_text(perms_, " ");
		set_text(trust_, " ");
		set_visible(install_, false);
		set_visible(uninstall_, false);
		set_visible(enable_, false);
		set_visible(icon_, false);
		set_visible(iconbox_, false);
		readme_conv_->clear();
		readme_view_->refresh();
		return;
	}
	const auto inst = installed_.find(p->id);
	const bool installed = inst != installed_.end();
	const mp::IndexVersion* best = mp::resolve(*index_, *p);
	const mp::IndexVersion* target = target_version(*p);
	const auto up = std::find_if(updates_.begin(), updates_.end(), [&](const mp::Update& u) { return u.id == p->id; });
	const auto dit = details_.find(p->id);
	const Details* d = dit != details_.end() ? &dit->second : nullptr;

	// icon
	const auto icon = icons_.find(p->id);
	const bool has_icon = icon != icons_.end() && icon->second != R_INVALID_ID;
	set_visible(icon_, has_icon);
	set_visible(iconbox_, !has_icon);
	if (has_icon) Rimage_set_texture(icon_, icon->second);
	else {
		std::string letters;
		for (char c : p->name)
			if (std::isupper(static_cast<unsigned char>(c)) && letters.size() < 2) letters += c;
		if (letters.empty() && !p->name.empty()) letters = static_cast<char>(std::toupper(static_cast<unsigned char>(p->name[0])));
		set_text(letters_, letters);
	}

	set_text(title_, p->name);
	std::string meta = p->publisher;
	if (installed) meta += std::string(kMid) + "v" + inst->second.version + " installed";
	if (best && (!installed || best->version != inst->second.version)) meta += std::string(kMid) + "v" + best->version + (installed ? " available" : "");
	if (d && !d->prepared.manifest.license.empty()) meta += std::string(kMid) + d->prepared.manifest.license;
	if (!p->tags.empty()) {
		std::string tags;
		for (const std::string& t : p->tags) tags += (tags.empty() ? "#" : "  #") + t;
		meta += std::string(kMid) + tags;
	}
	if (!p->repo.empty()) meta += "\n" + p->repo;
	set_text(meta_, meta);
	set_text(description_, p->description.empty() ? " " : p->description);

	// the buttons
	const bool revoked = installed && !inst->second.revoked.empty();
	set_visible(uninstall_, installed);
	set_visible(enable_, installed);
	if (installed) {
		Rbutton_set_text(enable_, revoked ? "Revoked" : inst->second.enabled ? "Disable" : "Enable");
		Rwidget_set_enabled(enable_, revoked || busy_ ? R_FALSE : R_TRUE);
		if (revoked) Rwidget_set_tooltip(enable_, ("The index revoked this version: " + inst->second.revoked).c_str());
		Rwidget_set_enabled(uninstall_, busy_ ? R_FALSE : R_TRUE);
	}
	const bool can_update = up != updates_.end() || (revoked && best && best->version != inst->second.version);
	set_visible(install_, (!installed && target) || can_update);
	if (!installed && !target) {
		// no version this editor can run
	} else if (can_update) {
		// away from a revoked version the way may be back
		const std::string to = up != updates_.end() ? up->to : best->version;
		const auto have = mp::SemVer::parse(inst->second.version), next = mp::SemVer::parse(to);
		Rbutton_set_text(install_, ((have && next && *next < *have ? "Go Back to " : "Update to ") + to).c_str());
	} else {
		Rbutton_set_text(install_, "Install");
	}
	const bool ready = d && d->state == Details::State::Ready;
	// a changed key: Install brings its warning back
	const bool key_changed = d && d->state == Details::State::Failed && d->prepared.key_changed;
	Rwidget_set_enabled(install_, (ready || key_changed) && !busy_ ? R_TRUE : R_FALSE);
	if (d && d->state == Details::State::Failed && !d->prepared.key_changed) Rwidget_set_tooltip(install_, d->prepared.error.c_str());

	// permissions, the signature
	if (!d || d->state == Details::State::Loading || d->state == Details::State::None) {
		set_text(perms_, target ? "Downloading and checking the package\xE2\x80\xA6" : "No version of this plugin runs on this Odin (it needs plugin API " + (p->versions.empty() ? std::string("?") : p->versions.front().odin) + ").");
		set_text(trust_, " ");
	} else if (d->state == Details::State::Failed) {
		set_text(perms_, d->prepared.permissions.empty() ? std::string("Unknown: the package was not accepted.") : join(d->prepared.permissions, ", "));
		set_text(trust_, "\xE2\x9A\xA0 Not installable: " + d->prepared.error);
	} else {
		std::string text;
		if (d->prepared.permissions.empty()) text = "No special permissions: it only adds what its manifest declares.";
		for (const std::string& perm : d->prepared.permissions) {
			const bool fresh = std::find(d->prepared.new_permissions.begin(), d->prepared.new_permissions.end(), perm) != d->prepared.new_permissions.end();
			text += (text.empty() ? "" : "\n") + std::string("\xE2\x80\xA2 ") + mp::permission_label(perm) + "  (" + perm + ")" + (fresh && installed && inst->second.version != d->prepared.source.version ? "  \xE2\x80\x94 new" : "");
		}
		set_text(perms_, text);
		const std::string fp = mp::key_fingerprint(d->prepared.publisher_key);
		const char* how = d->prepared.verdict.trust == mp::Trust::Pinned ? "the key pinned for this publisher"
			: d->prepared.verdict.trust == mp::Trust::FirstUse ? "pinned on install (first package of this publisher)" : "a new key you accepted";
		set_text(trust_, std::format("\xE2\x9C\x93 v{} verified: SHA-256 {}\xE2\x80\xA6, signed by {} (key {}), {}", d->version, d->prepared.verdict.sha256.substr(0, 12),
			p->publisher, fp, how));
	}
	if (revoked) set_text(trust_, "\xE2\x9B\x94 v" + inst->second.version + " was revoked by the index and is disabled: " + inst->second.revoked);

	// the key warning
	if (pending_ == Pending::KeyChange && d && d->prepared.key_changed) {
		set_visible(keywarn_, true);
		const std::string pinned = mp::key_fingerprint(mp::KeyStore::load(paths_.keys).pinned(p->publisher));
		set_text(keywarn_text_, "\xE2\x9A\xA0 " + p->publisher + " now signs with another key (" + mp::key_fingerprint(d->prepared.publisher_key) + ") than the one pinned when you first installed one of its plugins (" + pinned +
			"). This happens when a publisher changes its key, or when someone else publishes in its name. Trust the new key only if the publisher announced it.");
	}

	// the README (the package's), else the description
	readme_conv_->clear();
	std::string md = d && !d->prepared.readme.empty() ? d->prepared.readme : std::string();
	if (md.empty()) md = "# " + p->name + "\n\n" + (p->description.empty() ? std::string("No README.") : p->description);
	Json content = Json::array();
	content.push(Json::object({ { "type", "text" }, { "text", md } }));
	readme_conv_->apply(Json::object({ { "type", "assistant" },
		{ "message", Json::object({ { "id", "plugin-readme" }, { "role", "assistant" }, { "content", std::move(content) } }) } }));
	readme_conv_->settle();
	for (size_t i = 0; i < readme_conv_->size(); ++i) readme_conv_->block(i).revision = ++revision_;
	readme_view_->refresh();
	readme_view_->scroll_to_top();
}

// ---------------------------------------------------------------------------
//  install, update, uninstall
// ---------------------------------------------------------------------------

void PluginBrowse::install_clicked() {
	const mp::IndexPlugin* p = selected_plugin();
	const auto d = details_.find(selected_);
	if (!p || d == details_.end() || busy_) return;
	if (d->second.state != Details::State::Ready) {
		if (d->second.prepared.key_changed) {
			pending_ = Pending::KeyChange;
			show_selected();
		}
		return;
	}
	install(p->id); // (the consent sheet asks, unless it is an update that wants nothing new)
}

// the prepared package verified again and unpacked on a worker, then handed to the plugin manager: it asks
// for the permissions, puts the files in place and applies what the plugin adds
void PluginBrowse::install(const std::string& id) {
	const auto d = details_.find(id);
	if (d == details_.end() || d->second.state != Details::State::Ready || busy_) return;
	busy_ = true;
	pending_ = Pending::None;
	const bool update = installed_.count(id) > 0;
	set_status((update ? "Updating " : "Installing ") + id + " " + d->second.prepared.version + "\xE2\x80\xA6");
	show_selected();
	stage_and_install(d->second.prepared, [this, id, version = d->second.prepared.version, update](bool ok, const std::string& error) {
		busy_ = false;
		reload_installed();
		const mp::IndexPlugin* p = index_ ? index_->find(id) : nullptr;
		const std::string name = p ? p->name : id;
		if (ok) {
			if (installed_.count(id) && installed_[id].revoked.empty()) set_notice(notice_text_value_.find(name) != std::string::npos ? std::string() : notice_text_value_);
			// the publisher's other plugins were checked before this one pinned its key
			const std::string publisher = id.substr(0, id.find('.') + 1);
			std::erase_if(details_, [&](const auto& d) { return d.first.starts_with(publisher) && d.first != id && d.second.state != Details::State::Loading; });
			app_.toast().show(Toast::Kind::Info, (update ? "Updated " : "Installed ") + name + " " + version);
			std::fprintf(stderr, "[plugins] %s %s %s\n", update ? "updated" : "installed", id.c_str(), version.c_str());
		} else if (error == "cancelled") {
			std::fprintf(stderr, "[plugins] install cancelled %s\n", id.c_str());
		} else {
			app_.toast().show(Toast::Kind::Error, "Could not install " + name + ": " + error);
			std::fprintf(stderr, "[plugins] install failed %s: %s\n", id.c_str(), error.c_str());
			// checked again: what changed since (the publisher's pinned key) is then shown
			details_.erase(id);
			if (id == selected_) prepare_selected(false);
		}
		on_index(load_, {}, true);
	});
}

// `done` on the UI thread ("cancelled": the user did not approve it)
void PluginBrowse::stage_and_install(const mp::Prepared& prepared, std::function<void(bool ok, const std::string& error)> done) {
	const mp::MarketPaths paths = paths_;
	auto shared = std::make_shared<mp::Prepared>(prepared);
	run_async_slow([this, shared, paths, done = std::move(done), alive = std::weak_ptr<bool>(alive_)] {
		std::string error;
		auto staged = std::make_shared<std::optional<mp::Staged>>(mp::stage_prepared(*shared, paths, error));
		post_ui([this, shared, staged, paths, error, done, alive] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (!*staged) return done(false, error);
			PluginManager::InstallOptions options;
			options.source = "index";
			options.origin = shared->source.url;
			options.note = "Checked: SHA-256 and " + shared->publisher + "'s signature (key " + mp::key_fingerprint(shared->publisher_key) + ").";
			options.before_commit = [shared, paths](std::string& why) { return mp::pin_publisher(*shared, paths, why); };
			options.done = done;
			app_.plugins().install_staged(std::move(**staged), std::move(options));
		});
	});
}

void PluginBrowse::uninstall(const std::string& id) {
	if (id.empty() || busy_ || !installed_.count(id)) return;
	pending_ = Pending::None;
	const bool ok = app_.plugins().uninstall(id, false);
	if (ok) app_.toast().show(Toast::Kind::Info, "Uninstalled " + id);
	std::fprintf(stderr, "[plugins] uninstalled %s ok=%d\n", id.c_str(), ok ? 1 : 0);
	// its details say "install" again (the permissions are all new again)
	details_.erase(id);
	installed_changed();
	select(id);
}

void PluginBrowse::set_enabled(const std::string& id, bool on) {
	if (!installed_.count(id)) return;
	app_.plugins().set_enabled(id, on); // (it refuses a revoked one, and refreshes this view)
}

void PluginBrowse::update_all() {
	if (!index_ || updates_.empty() || busy_) return;
	busy_ = true;
	const mp::Index index = *index_;
	const std::vector<mp::Update> updates = updates_;
	const mp::MarketPaths paths = paths_;
	set_status(std::format("Updating {} plugin{}\xE2\x80\xA6", updates.size(), updates.size() == 1 ? "" : "s"));
	reload_installed();
	auto run = std::make_shared<UpdateRun>();
	run_async_slow([this, index, updates, paths, run, alive = std::weak_ptr<bool>(alive_)] {
		for (const mp::Update& u : updates) {
			const mp::IndexPlugin* p = index.find(u.id);
			const mp::IndexVersion* v = p ? mp::find_version(*p, u.to) : nullptr;
			if (!v) continue;
			mp::Prepared prepared = mp::prepare(*p, *v, mp::default_fetch, paths);
			if (!prepared.ok && !prepared.key_changed) run->failed.push_back(u.id + ": " + prepared.error);
			else if (prepared.key_changed || !prepared.new_permissions.empty()) run->ask.emplace_back(u.id, std::move(prepared)); // the user decides
			else run->ready.emplace_back(u.id, std::move(prepared));
		}
		post_ui([this, run, alive] {
			if (const auto a = alive.lock(); a && *a) next_update(run);
		});
	});
}

// one update after the other, then what happened
void PluginBrowse::next_update(const std::shared_ptr<UpdateRun>& run) {
	if (!run->ready.empty()) {
		auto [id, prepared] = std::move(run->ready.front());
		run->ready.erase(run->ready.begin());
		stage_and_install(prepared, [this, run, id, version = prepared.version](bool ok, const std::string& error) {
			if (ok) run->done.push_back(id + " " + version);
			else run->failed.push_back(id + ": " + error);
			next_update(run);
		});
		return;
	}
	busy_ = false;
	for (auto& [id, prepared] : run->ask) {
		Details& d = details_[id];
		d.version = prepared.version;
		d.state = prepared.ok ? Details::State::Ready : Details::State::Failed;
		d.prepared = std::move(prepared);
	}
	reload_installed();
	std::string text = run->done.empty() ? std::string() : std::format("Updated {}", join(run->done, ", "));
	if (!run->ask.empty()) text += (text.empty() ? "" : ". ") + std::format("{} need{} your approval", run->ask.size(), run->ask.size() == 1 ? "s" : "");
	if (!run->failed.empty()) text += (text.empty() ? "" : ". ") + std::string("Failed: ") + join(run->failed, "; ");
	if (!text.empty()) app_.toast().show(run->failed.empty() ? Toast::Kind::Info : Toast::Kind::Error, text);
	std::fprintf(stderr, "[plugins] update all: done=%zu ask=%zu failed=%zu\n", run->done.size(), run->ask.size(), run->failed.size());
	on_index(load_, {}, true);
	if (run->ask.empty()) return;
	const std::string first = run->ask.front().first;
	if (list_) list_->select_key(first, false);
	selected_ = first;
	const bool key = details_[first].prepared.key_changed;
	pending_ = key ? Pending::KeyChange : Pending::None;
	show_selected();
	if (!key) install(first);
}

// ---------------------------------------------------------------------------
//  tests
// ---------------------------------------------------------------------------

void PluginBrowse::test(const std::string& what) {
	auto arg = [&](size_t n) { return what.substr(n); };
	if (what == "open" || what.starts_with("open:")) open(what.size() > 5 ? arg(5) : std::string());
	else if (what == "close") {
		if (modal_) modal_->close();
	} else if (what.starts_with("search:")) {
		open();
		Rtext_input_set_text(search_, arg(7).c_str());
		search_timer_.cancel();
		query_ = arg(7);
		fill_list();
	} else if (what.starts_with("select:")) {
		open();
		if (list_) list_->select_key(arg(7), false);
		select(arg(7));
	} else if (what.starts_with("install:") || what.starts_with("update:")) {
		const std::string id = arg(what.find(':') + 1);
		if (selected_ != id) {
			if (list_) list_->select_key(id, false);
			select(id);
		}
		install_clicked();
	} else if (what == "approve") {
		app_.plugins().test("approve");
	} else if (what == "cancel") {
		app_.plugins().test("cancel");
		pending_ = Pending::None;
		show_selected();
	} else if (what == "trust") prepare_selected(true);
	else if (what == "updateall") update_all();
	else if (what.starts_with("uninstall:")) uninstall(arg(10));
	else if (what.starts_with("enable:")) set_enabled(arg(7), true);
	else if (what.starts_with("disable:")) set_enabled(arg(8), false);
	else if (what.starts_with("index:")) {
		// the [plugins] index setting written (as Settings would), then fetched
		const fs::path path = Config::user_file();
		std::string text;
		files::read(path, text);
		files::write(path, toml_edit::set(std::move(text), "plugins", "index", toml_edit::quote(arg(6))));
		refresh(true);
	} else if (what == "refresh") refresh(true);
	else if (what == "dump") {
		std::fprintf(stderr, "market:dump url=%s index=%s plugins=%zu offline=%d error=\"%s\" selected=%s pending=%d busy=%d\n", index_url().c_str(),
			index_ ? "yes" : "no", index_ ? index_->plugins.size() : size_t{ 0 }, load_.offline ? 1 : 0, load_.error.c_str(), selected_.c_str(),
			static_cast<int>(pending_), busy_ ? 1 : 0);
		std::fprintf(stderr, "market:dump recommended=%s\n", join(recommended_, ",").c_str());
		if (list_)
			for (const RichList::Row& row : list_->rows()) {
				std::string chip;
				for (const RichList::Seg& s : row.line1)
					if (s.right) chip = s.text;
				std::fprintf(stderr, "market:dump row %s%s [%s]\n", row.header ? "# " : "", row.header ? row.line1.front().text.c_str() : row.key.c_str(), chip.c_str());
			}
		for (const auto& [id, i] : installed_)
			std::fprintf(stderr, "market:dump installed %s %s enabled=%d source=%s granted=%s revoked=\"%s\"\n", id.c_str(), i.version.c_str(), i.enabled ? 1 : 0,
				i.source.c_str(), join(i.granted, "+").c_str(), i.revoked.c_str());
		for (const mp::Update& u : updates_) std::fprintf(stderr, "market:dump update %s %s -> %s\n", u.id.c_str(), u.from.c_str(), u.to.c_str());
		for (const auto& [id, d] : details_)
			std::fprintf(stderr, "market:dump details %s %s state=%d trust=%d perms=%s new=%s error=\"%s\" readme=%zu\n", id.c_str(), d.version.c_str(),
				static_cast<int>(d.state), static_cast<int>(d.prepared.verdict.trust), join(d.prepared.permissions, "+").c_str(),
				join(d.prepared.new_permissions, "+").c_str(), d.prepared.error.c_str(), d.prepared.readme.size());
		std::fprintf(stderr, "market:dump status=\"%s\"\n", status_ != R_INVALID_ID ? Rlabel_get_text(status_) : "");
		std::fprintf(stderr, "market:dump consent=%d keywarn=%d notice=\"%s\" keys=%zu\n", app_.plugins().asking() ? 1 : 0,
			keywarn_ != R_INVALID_ID && Rwidget_get_visibility(keywarn_) == R_VISIBLE ? 1 : 0, notice_text_value_.c_str(), mp::KeyStore::load(paths_.keys).keys.size());
	}
}

} // namespace ed
