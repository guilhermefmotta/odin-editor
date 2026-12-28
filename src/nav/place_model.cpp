#include "nav/place_model.hpp"

#include "core/fuzzy.hpp"
#include "core/json.hpp"

#include <algorithm>

namespace ed::nav {

bool Place::same(const Place& other) const {
	if (!session.empty() || !other.session.empty()) return session == other.session;
	return workspace == other.workspace;
}

void Mru::touch(const Place& place, int64_t now_ms) {
	if (place.empty()) return;
	const int at = index_of(place);
	if (at == 0 && entries_.front().place == place) {
		entries_.front().used_ms = now_ms;
		dirty_ = true;
		return;
	}
	if (at > 0) entries_.erase(entries_.begin() + at);
	else if (at == 0) entries_.erase(entries_.begin());
	entries_.insert(entries_.begin(), MruEntry{ place, now_ms });
	if (entries_.size() > cap_) entries_.resize(cap_);
	dirty_ = true;
}

bool Mru::remove_session(const std::string& key) {
	const size_t before = entries_.size();
	std::erase_if(entries_, [&key](const MruEntry& e) { return e.place.session == key; });
	if (entries_.size() == before) return false;
	dirty_ = true;
	return true;
}

bool Mru::remove_workspace(const std::string& id) {
	const size_t before = entries_.size();
	std::erase_if(entries_, [&id](const MruEntry& e) { return e.place.session.empty() && e.place.workspace == id; });
	if (entries_.size() == before) return false;
	dirty_ = true;
	return true;
}

int Mru::index_of(const Place& place) const {
	for (size_t i = 0; i < entries_.size(); ++i) {
		if (entries_[i].place.same(place)) return static_cast<int>(i);
	}
	return -1;
}

std::string Mru::to_json() const {
	Json items = Json::array();
	for (const MruEntry& e : entries_) {
		Json o = Json::object();
		if (!e.place.workspace.empty()) o.set("workspace", Json(e.place.workspace));
		if (!e.place.session.empty()) o.set("session", Json(e.place.session));
		o.set("used", Json(static_cast<long long>(e.used_ms)));
		items.push(std::move(o));
	}
	Json out = Json::object();
	out.set("version", Json(1));
	out.set("places", std::move(items));
	return out.dump();
}

bool Mru::from_json(std::string_view text) {
	const std::optional<Json> json = Json::parse(text);
	if (!json || !json->is_object()) return false;
	const Json& items = (*json)["places"];
	if (!items.is_array()) return false;
	entries_.clear();
	for (const Json& o : items.items()) {
		MruEntry e;
		e.place.workspace = o["workspace"].as_string_or("");
		e.place.session = o["session"].as_string_or("");
		e.used_ms = static_cast<int64_t>(o["used"].as_number(0));
		if (e.place.empty() || index_of(e.place) >= 0) continue;
		entries_.push_back(std::move(e));
		if (entries_.size() >= cap_) break;
	}
	dirty_ = false;
	return true;
}

void History::left(Stop from) {
	if (from.place.empty()) return;
	forward_.clear();
	if (!back_.empty() && back_.back().place.same(from.place)) {
		back_.back() = std::move(from); // the same place again: where its chat is now
		return;
	}
	back_.push_back(std::move(from));
	if (back_.size() > cap_) back_.erase(back_.begin());
}

std::optional<Stop> History::step(std::vector<Stop>& from, std::vector<Stop>& to, Stop here, const std::function<bool(const Place&)>& valid) {
	while (!from.empty()) {
		Stop target = std::move(from.back());
		from.pop_back();
		if (target.place.same(here.place)) continue;
		if (valid && !valid(target.place)) continue;
		if (!here.place.empty() && (to.empty() || !to.back().place.same(here.place))) to.push_back(std::move(here));
		if (to.size() > cap_) to.erase(to.begin());
		return target;
	}
	return std::nullopt;
}

std::optional<Stop> History::back(Stop here, const std::function<bool(const Place&)>& valid) { return step(back_, forward_, std::move(here), valid); }

std::optional<Stop> History::forward(Stop here, const std::function<bool(const Place&)>& valid) { return step(forward_, back_, std::move(here), valid); }

void History::clear() {
	back_.clear();
	forward_.clear();
}

std::vector<size_t> rank(const std::vector<std::string>& texts, std::string_view query, size_t limit) {
	std::vector<size_t> out;
	const fuzzy::Pattern pattern(query);
	if (pattern.empty()) {
		for (size_t i = 0; i < texts.size() && out.size() < limit; ++i) out.push_back(i);
		return out;
	}
	std::vector<fuzzy::Hit> hits;
	for (size_t i = 0; i < texts.size(); ++i) {
		if (const std::optional<fuzzy::Hit> h = pattern.hit(texts[i], static_cast<uint32_t>(i))) hits.push_back(*h);
	}
	fuzzy::keep_best(hits, limit);
	for (const fuzzy::Hit& h : hits) out.push_back(h.index);
	return out;
}

} // namespace ed::nav
