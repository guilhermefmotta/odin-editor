#include "browser/browser_page.hpp"

#include "app/editor_app.hpp"
#include "browser/browser.hpp"
#include "core/raven.hpp"

#include <algorithm>
#include <format>

namespace ed::browser {

namespace {
#ifdef __APPLE__
constexpr const char* kModClick = "\xE2\x8C\x98-click";
#else
constexpr const char* kModClick = "Ctrl+click";
#endif
} // namespace

BrowserPage::BrowserPage(EditorApp& app, Rid scope) : app_(app), scope_(scope) {
	if (const Rid links = find("set.browser.links"); links != R_INVALID_ID) {
		Rcombo_box_add_item(links, "Automatic: localhost here, other sites in your browser");
		Rcombo_box_add_item(links, "The embedded browser");
		Rcombo_box_add_item(links, "Your browser");
		Rcombo_box_set_changed_callback(links, [](Rid, int index, void* u) {
			auto* self = static_cast<BrowserPage*>(u);
			if (self->filling_ || index < 0) return;
			self->app_.browser().settings().links = index == 1 ? LinkMode::Internal : index == 2 ? LinkMode::External : LinkMode::Auto;
			self->save();
		}, this);
	}
	auto check = [this](const char* name, bool BrowserSettings::* field) {
		const Rid c = find(name);
		if (c == R_INVALID_ID) return;
		binds_.push_back(std::make_unique<Bind>(Bind{ this, field }));
		Bind* bind = binds_.back().get();
		Rcheckbox_set_changed_callback(c, [](Rid box, int, void* u) {
			auto* b = static_cast<Bind*>(u);
			if (b->self->filling_) return;
			b->self->app_.browser().settings().*(b->field) = Rcheckbox_is_checked(box) != 0;
			b->self->save();
		}, bind);
	};
	check("set.browser.reload", &BrowserSettings::reload_on_save);
	check("set.browser.notify", &BrowserSettings::notify_errors);
	check("set.browser.agents", &BrowserSettings::agents_control);
	if (const Rid chrome = find("set.browser.chrome"); chrome != R_INVALID_ID)
		Rtext_input_set_committed_callback(chrome, [](Rid, const char* text, void* u) {
			auto* self = static_cast<BrowserPage*>(u);
			if (self->filling_) return;
			std::string path = text ? text : "";
			while (!path.empty() && (path.back() == ' ' || path.back() == '\n')) path.pop_back();
			self->app_.browser().settings().chrome = path;
			self->save();
			self->app_.status("Browser: {} (the next time it starts).", path.empty() ? std::string("found automatically") : path);
		}, this);
	if (const Rid input = find("set.browser.site"); input != R_INVALID_ID)
		Rtext_input_set_committed_callback(input, [](Rid, const char*, void* u) { static_cast<BrowserPage*>(u)->add_site(); }, this);
	if (const Rid b = find("set.browser.site.add"); b != R_INVALID_ID)
		Rbutton_set_clicked_callback(b, [](Rid, void* u) { static_cast<BrowserPage*>(u)->add_site(); }, this);
	if (const Rid b = find("set.browser.site.remove"); b != R_INVALID_ID)
		Rbutton_set_clicked_callback(b, [](Rid, void* u) {
			auto* self = static_cast<BrowserPage*>(u);
			auto& sites = self->app_.browser().settings().external_sites;
			const int i = Rlist_view_get_selected(self->find("set.browser.sites"));
			if (i < 0 || static_cast<size_t>(i) >= sites.size()) return;
			sites.erase(sites.begin() + i);
			self->save();
			self->fill();
		}, this);
	if (const Rid b = find("set.browser.site.reset"); b != R_INVALID_ID)
		Rbutton_set_clicked_callback(b, [](Rid, void* u) {
			auto* self = static_cast<BrowserPage*>(u);
			self->app_.browser().settings().external_sites = default_external_sites();
			self->save();
			self->fill();
		}, this);
}

Rid BrowserPage::find(const char* name) const { return scope_ == R_INVALID_ID ? R_INVALID_ID : Rwidget_find(scope_, name); }

void BrowserPage::fill() {
	filling_ = true;
	const BrowserSettings& s = app_.browser().settings();
	if (const Rid links = find("set.browser.links"); links != R_INVALID_ID)
		Rcombo_box_set_selected(links, s.links == LinkMode::Internal ? 1 : s.links == LinkMode::External ? 2 : 0);
	if (const Rid c = find("set.browser.reload"); c != R_INVALID_ID) Rcheckbox_set_checked(c, s.reload_on_save);
	if (const Rid c = find("set.browser.notify"); c != R_INVALID_ID) Rcheckbox_set_checked(c, s.notify_errors);
	if (const Rid c = find("set.browser.agents"); c != R_INVALID_ID) Rcheckbox_set_checked(c, s.agents_control);
	if (const Rid t = find("set.browser.chrome"); t != R_INVALID_ID) Rtext_input_set_text(t, s.chrome.c_str());
	if (const Rid list = find("set.browser.sites"); list != R_INVALID_ID) {
		Rlist_view_clear_items(list);
		for (const std::string& site : s.external_sites) Rlist_view_add_item(list, site.c_str());
	}
	const std::string name = app_.browser().system_browser_name();
	set_text(find("set.browser.sites.note"),
		std::format("Links to these sites (and their subdomains) open in {}, from a session's chat, the editor or an agent's browser_open; "
					"{} opens one in the embedded browser anyway. For sites that need your login (claude.ai) or keep "
					"asking the embedded browser to prove it is a person.",
			name, kModClick));
	filling_ = false;
}

void BrowserPage::add_site() {
	const Rid input = find("set.browser.site");
	const char* text = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	const std::string site = normalize_site(text ? text : "");
	if (site.empty()) {
		if (text && *text) app_.status("Not a site: type a domain such as example.com");
		return;
	}
	auto& sites = app_.browser().settings().external_sites;
	if (std::find(sites.begin(), sites.end(), site) == sites.end()) sites.push_back(site);
	save();
	Rtext_input_set_text(input, "");
	fill();
}

void BrowserPage::save() { app_.browser().settings().save(); }

} // namespace ed::browser
