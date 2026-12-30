#include "plugins/plugin_manager_modal.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"
#include "plugins/host_client.hpp"
#include "plugins/plugin_browse.hpp"
#include "plugins/plugin_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>

namespace ed {

namespace {

using Seg = RichList::Seg;
using Tone = RichList::Tone;

Seg seg(std::string text, Tone tone = Tone::Text) {
	Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string reveal_label() {
#ifdef __APPLE__
	return "Reveal in Finder";
#elif defined(_WIN32)
	return "Show in Explorer";
#else
	return "Show in File Manager";
#endif
}

std::string source_label(const std::string& source) {
	if (source == "url") return "from a URL";
	if (source == "index") return "from the plugin index";
	if (source == "folder") return "from a folder";
	if (source == "dev") return "in development";
	return "from a file";
}

} // namespace

PluginsModal::PluginsModal(EditorApp& app, PluginManager& manager) : app_(app), manager_(manager) {}
PluginsModal::~PluginsModal() = default;

bool PluginsModal::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Plugins", "puzzle", "plugins.content");
	modal_->set_size_policy("plugins", 0.74f, 0.78f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "plugins.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = find_widget(root_, "plugins.filter");
	count_ = find_widget(root_, "plugins.count");
	title_ = find_widget(root_, "plugins.title");
	meta_ = find_widget(root_, "plugins.meta");
	description_ = find_widget(root_, "plugins.description");
	note_ = find_widget(root_, "plugins.note");
	toggle_ = find_widget(root_, "plugins.toggle");
	uninstall_ = find_widget(root_, "plugins.uninstall");
	reveal_ = find_widget(root_, "plugins.reveal");
	file_ = find_widget(root_, "plugins.file");
	url_ = find_widget(root_, "plugins.url");
	tab_installed_ = find_widget(root_, "plugins.tab.installed");
	tab_browse_ = find_widget(root_, "plugins.tab.browse");
	installed_box_ = find_widget(root_, "plugins.installed");
	tabs_space_ = find_widget(root_, "plugins.space");
	browse_ = find_widget(root_, "plugins.browse");
	restart_ = find_widget(root_, "plugins.restart");
	if (reveal_ != R_INVALID_ID) Rbutton_set_text(reveal_, reveal_label().c_str());

	auto place = [this](const char* box_name, Rid child) {
		if (const Rid box = find_widget(root_, box_name); box != R_INVALID_ID) {
			Rwidget_add_child(box, child);
			Rslot_set_fill(child, 1.0f);
		}
	};
	list_ = std::make_unique<RichList>();
	list_->set_grouped(true);
	list_->set_empty_text("No plugin installed. Install one from a file or a URL.");
	place("plugins.list", list_->widget());
	details_ = std::make_unique<RichList>();
	details_->set_grouped(true);
	details_->set_empty_text(" ");
	place("plugins.details", details_->widget());
	Rwidget_set_focusable(details_->widget(), R_FALSE);

	list_->on_select = [this](int) { fill_details(); };
	list_->on_action = [this](int index, const std::string& action) {
		if (action != "toggle" || index < 0 || static_cast<size_t>(index) >= row_ids_.size()) return;
		const std::string id = row_ids_[static_cast<size_t>(index)];
		post_ui([this, id] {
			const auto p = manager_.installed(id);
			if (p) manager_.set_enabled(id, !p->state.enabled);
		});
	};
	details_->on_select = [this](int) { details_->select(-1); };

	auto on_button = [](Rid button, void* user_data) {
		auto* self = static_cast<PluginsModal*>(user_data);
		post_ui([self, button] {
			if (button == self->toggle_) self->toggle_selected();
			else if (button == self->uninstall_) self->uninstall_selected();
			else if (button == self->reveal_) self->reveal_selected();
			else if (button == self->restart_) self->manager_.restart(self->selected_id());
			else if (button == self->file_) self->manager_.install_from_file();
			else if (button == self->url_) self->manager_.install_from_url();
			else if (button == self->tab_installed_) self->show_browse(false);
			else if (button == self->tab_browse_) self->show_browse(true);
		});
	};
	for (Rid b : { toggle_, uninstall_, reveal_, file_, url_, tab_installed_, tab_browse_, restart_ })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, on_button, this);
	if (filter_ != R_INVALID_ID) {
		Rtext_input_set_changed_callback(filter_, [](Rid, const char*, void* user_data) {
			auto* self = static_cast<PluginsModal*>(user_data);
			if (!self->filling_) self->fill_list();
		}, this);
	}
	modal_->on_open = [this] {
		if (filter_ != R_INVALID_ID && !browsing_) Rwidget_focus(filter_);
	};
	return true;
}

void PluginsModal::open() {
	if (!build()) return;
	modal_->open();
	refresh();
}

void PluginsModal::close() {
	if (modal_) modal_->close();
}

bool PluginsModal::visible() const { return modal_ && modal_->visible(); }

void PluginsModal::browse() {
	open();
	show_browse(true);
}

void PluginsModal::show_browse(bool browse) {
	if (!build()) return;
	browsing_ = browse;
	set_class(tab_installed_, "active", !browse);
	set_class(tab_browse_, "active", browse);
	set_visible(installed_box_, !browse);
	set_visible(browse_, browse);
	set_visible(filter_, !browse);
	set_visible(tabs_space_, browse);
	if (browse) app_.plugin_browse().mount(find_widget(root_, "plugins.browse"));
	if (Rid w = app_.window(); w != R_INVALID_ID) Rwindow_request_redraw(w);
}

void PluginsModal::refresh() {
	if (!modal_ || root_ == R_INVALID_ID) return;
	fill_list();
}

std::string PluginsModal::selected_id() const {
	if (!list_) return {};
	const int i = list_->selected();
	if (i < 0 || static_cast<size_t>(i) >= row_ids_.size()) return {};
	const std::string& id = row_ids_[static_cast<size_t>(i)];
	return id.starts_with("rec:") ? std::string() : id;
}

void PluginsModal::fill_list() {
	if (!list_) return;
	const std::string query = filter_ != R_INVALID_ID ? lower(Rtext_input_get_text(filter_) ? Rtext_input_get_text(filter_) : "") : std::string();
	const std::vector<plugins::Installed> all = manager_.list();
	std::vector<RichList::Row> rows;
	row_ids_.clear();
	auto matches = [&](const std::string& a, const std::string& b, const std::string& c) {
		return query.empty() || lower(a).find(query) != std::string::npos || lower(b).find(query) != std::string::npos || lower(c).find(query) != std::string::npos;
	};
	std::vector<const plugins::Installed*> shown;
	for (const plugins::Installed& p : all)
		if (matches(p.manifest.name, p.manifest.id, p.manifest.publisher)) shown.push_back(&p);
	if (!shown.empty()) {
		RichList::Row head;
		head.key = "hdr:installed";
		head.header = true;
		head.line1.push_back(seg(std::format("INSTALLED ({})", shown.size()), Tone::Dim));
		rows.push_back(std::move(head));
		row_ids_.emplace_back();
	}
	for (const plugins::Installed* p : shown) {
		RichList::Row r;
		r.key = p->manifest.id;
		Seg name = seg(p->manifest.name);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(std::move(name));
		Seg version = seg(p->manifest.version, Tone::Dim);
		version.size = -1;
		r.line1.push_back(std::move(version));
		Seg toggle;
		toggle.toggle = true;
		toggle.on = p->state.enabled;
		toggle.action = "toggle";
		toggle.tip = p->state.enabled ? "On: click to disable it" : "Off: click to enable it";
		toggle.right = true;
		r.line1.push_back(std::move(toggle));
		Seg pub = seg(p->manifest.publisher, Tone::Dim);
		pub.size = -1;
		r.line2.push_back(std::move(pub));
		if (!p->error.empty()) {
			Seg chip = seg("Broken", Tone::Danger);
			chip.chip = true;
			chip.size = -1;
			r.line2.push_back(std::move(chip));
		} else if (!manager_.revoked(p->manifest.id).empty()) {
			Seg chip = seg("Revoked", Tone::Danger);
			chip.chip = true;
			chip.size = -1;
			r.line2.push_back(std::move(chip));
		} else if (std::string why; p->state.enabled && (manager_.host().state(p->manifest.id, &why), !why.empty())) {
			Seg chip = seg("Stopped", Tone::Danger);
			chip.chip = true;
			chip.size = -1;
			chip.tip = why;
			r.line2.push_back(std::move(chip));
		} else if (p->state.source == "dev") {
			Seg chip = seg("Development", Tone::Info);
			chip.chip = true;
			chip.size = -1;
			r.line2.push_back(std::move(chip));
		} else if (!p->state.enabled) {
			Seg chip = seg("Disabled", Tone::Warning);
			chip.chip = true;
			chip.size = -1;
			r.line2.push_back(std::move(chip));
		}
		Seg desc = seg(p->manifest.description, Tone::Faint);
		desc.size = -1;
		desc.fill = true;
		r.line2.push_back(std::move(desc));
		rows.push_back(std::move(r));
		row_ids_.push_back(p->manifest.id);
	}
	// what the workspace's .odin/plugins.toml recommends and is not installed: offered, never installed
	const std::vector<std::string> missing = manager_.recommended_missing();
	if (!missing.empty()) {
		RichList::Row head;
		head.key = "hdr:recommended";
		head.header = true;
		head.line1.push_back(seg(std::format("RECOMMENDED BY THIS PROJECT ({})", missing.size()), Tone::Dim));
		rows.push_back(std::move(head));
		row_ids_.emplace_back();
		for (const std::string& id : missing) {
			RichList::Row r;
			r.key = "rec:" + id;
			Seg name = seg(id);
			name.fill = true;
			r.line1.push_back(std::move(name));
			Seg chip = seg("Not installed", Tone::Info);
			chip.chip = true;
			chip.size = -1;
			chip.right = true;
			r.line1.push_back(std::move(chip));
			Seg hint = seg("Named in .odin/plugins.toml: install it from Browse, a file or a URL", Tone::Faint);
			hint.size = -1;
			hint.fill = true;
			r.line2.push_back(std::move(hint));
			rows.push_back(std::move(r));
			row_ids_.push_back("rec:" + id);
		}
	}
	filling_ = true;
	const std::string before = selected_id();
	list_->set_rows(std::move(rows));
	if (!before.empty()) list_->select_key(before);
	if (selected_id().empty()) {
		for (size_t i = 0; i < row_ids_.size(); ++i) {
			if (!row_ids_[i].empty() && !row_ids_[i].starts_with("rec:")) {
				list_->select(static_cast<int>(i));
				break;
			}
		}
	}
	filling_ = false;
	const size_t enabled = static_cast<size_t>(std::count_if(all.begin(), all.end(), [](const plugins::Installed& p) { return p.state.enabled && p.error.empty(); }));
	set_text(count_, all.empty() ? std::string("No plugins") : std::format("{} installed, {} enabled", all.size(), enabled));
	fill_details();
}

void PluginsModal::fill_details() {
	if (!details_) return;
	const std::string id = selected_id();
	const auto p = id.empty() ? std::nullopt : manager_.installed(id);
	const bool has = p.has_value();
	set_visible(toggle_, has);
	set_visible(uninstall_, has);
	set_visible(reveal_, has);
	set_visible(restart_, false);
	if (!p) {
		set_text(title_, manager_.list().empty() ? "No plugins yet" : "No plugin selected");
		set_text(meta_, manager_.list().empty() ? "Install a .odinplugin from a file or a URL, or find one in Browse." : " ");
		set_text(description_, " ");
		set_text(note_, " ");
		details_->set_rows({});
		return;
	}
	const plugins::Manifest& m = p->manifest;
	set_text(title_, m.name);
	std::string meta = std::format("{} · {} · by {}", m.id, m.version, m.publisher);
	if (!m.license.empty()) meta += " · " + m.license;
	meta += " · " + source_label(p->state.source);
	set_text(meta_, meta);
	set_text(description_, m.description.empty() ? std::string(" ") : m.description);
	Rbutton_set_text(toggle_, p->state.enabled ? "Disable" : "Enable");
	const PluginManager::Applied* a = manager_.applied(id);
	const std::string revoked = manager_.revoked(id);
	const bool dev = p->state.source == "dev";
	set_visible(toggle_, !dev);
	set_visible(uninstall_, !dev);
	Rwidget_set_enabled(toggle_, revoked.empty() ? R_TRUE : R_FALSE);
	std::string why;
	const std::string state = manager_.host().state(id, &why);
	const bool stopped = p->state.enabled && !why.empty();
	set_visible(restart_, stopped);
	set_text(note_, !p->error.empty()         ? p->error
		: !revoked.empty()                    ? "Revoked by the plugin index, disabled: " + revoked
		: !p->state.enabled                   ? std::string("Disabled: nothing of it is in use")
		: stopped                             ? "Its code stopped: " + why
		: m.has_code() && state == "loading"  ? std::string("Its code is starting")
		: m.has_code() && !(a && a->activated) ? std::string("Enabled: its code starts when it is needed")
		: dev                                 ? std::string("Loaded from its folder, again when a file changes")
											  : std::string("Enabled: everything it adds is in use"));

	std::vector<RichList::Row> rows;
	auto header = [&](const std::string& text) {
		RichList::Row h;
		h.key = "hdr:" + text;
		h.header = true;
		h.line1.push_back(seg(text, Tone::Dim));
		rows.push_back(std::move(h));
	};
	auto line = [&](const std::string& text, Tone tone = Tone::Text, const std::string& detail = {}) {
		RichList::Row r;
		r.key = "row:" + std::to_string(rows.size());
		Seg s = seg(text, tone);
		s.fill = true;
		r.line1.push_back(std::move(s));
		if (!detail.empty()) {
			Seg d = seg(detail, Tone::Dim);
			d.size = -1;
			d.fill = true;
			r.line2.push_back(std::move(d));
		}
		rows.push_back(std::move(r));
	};
	const std::vector<std::string> adds = plugins::describe_contributions(m);
	header("ADDS");
	if (adds.empty()) line("Nothing declarative", Tone::Dim);
	for (const std::string& s : adds) line(s);
	if (a && !a->themes.empty()) {
		std::string names;
		for (const std::string& t : a->themes) names += (names.empty() ? "" : ", ") + t;
		line("In Settings › Appearance: " + names, Tone::Dim);
	}
	header("PERMISSIONS");
	if (m.permissions.empty()) line("None: it only adds the things above", Tone::Dim);
	for (const std::string& perm : m.permissions) {
		const bool granted = std::find(p->state.granted.begin(), p->state.granted.end(), perm) != p->state.granted.end();
		line(plugins::permission_label(perm), granted ? Tone::Text : Tone::Warning, granted ? perm + " · approved" : perm + " · not approved");
	}
	if (!m.settings.empty()) {
		header("SETTINGS");
		for (const plugins::Setting& s : m.settings) {
			const std::string def = s.default_value.is_null() ? std::string("no default") : "default " + s.default_value.dump();
			line(s.key + " (" + s.type + ")", Tone::Text, (s.description.empty() ? std::string() : s.description + " · ") + def + " · [plugins." + m.id + "] in editor.toml");
		}
	}
	if (!m.activation.empty() && m.has_code()) {
		header("STARTS ON");
		std::string events;
		for (const std::string& e : m.activation) events += (events.empty() ? "" : ", ") + e;
		line(events, Tone::Dim);
	}
	if (a && !a->warnings.empty()) {
		header("NOTES");
		for (const std::string& w : a->warnings) line(w, Tone::Warning);
	}
	details_->set_rows(std::move(rows));
}

void PluginsModal::toggle_selected() {
	const std::string id = selected_id();
	if (id.empty()) return;
	const auto p = manager_.installed(id);
	if (p) manager_.set_enabled(id, !p->state.enabled);
}

void PluginsModal::uninstall_selected() {
	const std::string id = selected_id();
	if (!id.empty()) manager_.uninstall(id, true);
}

void PluginsModal::reveal_selected() {
	const std::string id = selected_id();
	if (id.empty()) return;
	const std::string path = files::generic(manager_.installed(id) ? manager_.installed(id)->dir : manager_.store().dir_of(id));
#ifdef __APPLE__
	std::vector<std::string> argv = { "open", "-R", path };
#elif defined(_WIN32)
	std::vector<std::string> argv = { "explorer", "/select," + fs::path(path).make_preferred().string() };
#else
	std::vector<std::string> argv = { "xdg-open", files::generic(fs::path(path).parent_path()) };
#endif
	run_async([argv] { Process::run(argv, {}); });
}

bool PluginsModal::test(const std::string& command) {
	if (command == "open") open();
	else if (command == "close") close();
	else if (command == "browse") browse();
	else if (command == "installed") {
		open();
		show_browse(false);
	} else if (command.starts_with("select:")) {
		if (!build()) return true;
		const int n = std::atoi(command.c_str() + 7);
		// the n-th plugin row (headers skipped)
		int seen = 0;
		for (size_t i = 0; i < row_ids_.size(); ++i) {
			if (row_ids_[i].empty()) continue;
			if (seen++ == n) {
				list_->select(static_cast<int>(i), true);
				break;
			}
		}
	} else if (command.starts_with("filter:") && !manager_.host().dialog_open()) {
		open();
		if (filter_ != R_INVALID_ID) Rtext_input_set_text(filter_, command.substr(7).c_str());
		fill_list();
	} else if (command == "dump") {
		std::fprintf(stderr, "[plugins] modal visible=%d browse=%d rows=%zu selected=%s\n", visible() ? 1 : 0, browsing_ ? 1 : 0, row_ids_.size(), selected_id().c_str());
		if (list_)
			for (const RichList::Row& r : list_->rows()) {
				std::string text;
				for (const Seg& s : r.line1) text += s.text + (s.toggle ? (s.on ? "[on]" : "[off]") : "") + " ";
				std::fprintf(stderr, "[plugins]   row %s: %s\n", r.key.c_str(), text.c_str());
			}
		if (details_)
			for (const RichList::Row& r : details_->rows()) std::fprintf(stderr, "[plugins]   detail: %s\n", r.line1.empty() ? "" : r.line1.front().text.c_str());
		if (note_ != R_INVALID_ID) std::fprintf(stderr, "[plugins]   note: %s\n", Rlabel_get_text(note_));
	} else return false;
	return true;
}

} // namespace ed
