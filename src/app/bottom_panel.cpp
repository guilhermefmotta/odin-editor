#include "app/bottom_panel.hpp"

#include <vector>

namespace ed {

BottomPanel::~BottomPanel() {
	if (tabs_ != R_INVALID_ID && Rwidget_is_valid(tabs_)) Rtab_view_set_close_callback(tabs_, nullptr, nullptr);
}

void BottomPanel::attach(Rid tabs, std::function<void(bool)> set_visible) {
	tabs_ = tabs;
	set_visible_ = std::move(set_visible);
	if (tabs_ != R_INVALID_ID) Rtab_view_set_close_callback(tabs_, &BottomPanel::on_tab_close, this);
}

// Raven asks before deleting a page: the routing below decides, Raven never deletes it itself
int BottomPanel::on_tab_close(Rid, int, Rid content, void* user_data) {
	static_cast<BottomPanel*>(user_data)->close(content);
	return R_FALSE;
}

void BottomPanel::prune() {
	std::erase_if(pages_, [](const auto& item) { return !Rwidget_is_valid(item.first); });
}

void BottomPanel::keep(Rid page, std::string title) {
	if (page == R_INVALID_ID) return;
	Entry& e = pages_[page];
	e.kept = true;
	e.title = std::move(title);
}

void BottomPanel::on_close(Rid page, CloseHandler handler) {
	if (page == R_INVALID_ID) return;
	pages_[page].handler = std::move(handler);
}

void BottomPanel::forget(Rid page) { pages_.erase(page); }

bool BottomPanel::shown(Rid page) const {
	return page != R_INVALID_ID && tabs_ != R_INVALID_ID && Rwidget_is_valid(page) && Rwidget_get_parent(page) == tabs_;
}

void BottomPanel::add(Rid page, const std::string& title) {
	if (page == R_INVALID_ID || tabs_ == R_INVALID_ID || !Rwidget_is_valid(page)) return;
	if (const auto it = pages_.find(page); it != pages_.end() && it->second.kept && !title.empty()) it->second.title = title;
	if (shown(page)) {
		if (!title.empty()) Rtab_view_set_tab_title(tabs_, page, title.c_str());
		return;
	}
	Rtab_view_add_tab(tabs_, title.c_str(), page);
}

void BottomPanel::show(Rid page) {
	if (page == R_INVALID_ID || tabs_ == R_INVALID_ID || !Rwidget_is_valid(page)) return;
	if (!shown(page)) {
		const auto it = pages_.find(page);
		Rtab_view_add_tab(tabs_, it != pages_.end() ? it->second.title.c_str() : "", page);
	}
	if (set_visible_) set_visible_(true);
	Rtab_view_show_tab(tabs_, page);
}

void BottomPanel::set_title(Rid page, const std::string& title) {
	if (const auto it = pages_.find(page); it != pages_.end()) it->second.title = title;
	if (shown(page)) Rtab_view_set_tab_title(tabs_, page, title.c_str());
}

bool BottomPanel::close(Rid page) {
	if (!shown(page)) return false;
	prune();
	const auto it = pages_.find(page);
	if (it != pages_.end() && it->second.kept) {
		// hidden: out of the bar, still its owner's
		it->second.title = Rtab_view_get_tab_title(tabs_, page);
		Rwidget_remove_child(tabs_, page);
		collapse_if_empty();
		return true;
	}
	if (it != pages_.end() && it->second.handler) {
		const CloseHandler handler = it->second.handler; // the handler may forget the page
		if (!handler(page)) return false;
	}
	pages_.erase(page);
	if (shown(page)) Rwidget_destroy(page);
	collapse_if_empty();
	return true;
}

void BottomPanel::close_others(Rid page) {
	std::vector<Rid> others;
	for (int i = 0, n = count(); i < n; ++i) {
		if (const Rid p = Rtab_view_get_tab(tabs_, i); p != page) others.push_back(p);
	}
	for (Rid p : others) close(p);
	if (shown(page)) Rtab_view_show_tab(tabs_, page);
}

void BottomPanel::close_all() {
	std::vector<Rid> all;
	for (int i = 0, n = count(); i < n; ++i) all.push_back(Rtab_view_get_tab(tabs_, i));
	for (Rid p : all) close(p);
}

Rid BottomPanel::active() const {
	if (tabs_ == R_INVALID_ID) return R_INVALID_ID;
	return Rtab_view_get_tab(tabs_, Rtab_view_get_active(tabs_));
}

int BottomPanel::count() const { return tabs_ != R_INVALID_ID ? Rtab_view_get_tab_count(tabs_) : 0; }

void BottomPanel::collapse_if_empty() {
	if (count() == 0 && set_visible_) set_visible_(false);
}

} // namespace ed
