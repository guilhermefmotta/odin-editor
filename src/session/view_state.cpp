#include "session/view_state.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <system_error>

namespace ed::session {

namespace {

bool blank(std::string_view text) {
	return std::all_of(text.begin(), text.end(), [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
}

Json ref_json(const BlockRef& r) {
	Json a = Json::array();
	a.push(Json(static_cast<unsigned long long>(r.index)));
	a.push(Json(static_cast<unsigned long long>(r.hash)));
	return a;
}

// [index, hash, ...]: the ref at `at` of an array (false: not one)
bool ref_from(const Json& a, size_t at, BlockRef& out) {
	if (!a.is_array() || a.size() < at + 2) return false;
	const Json& i = a.items()[at];
	const Json& h = a.items()[at + 1];
	if (!i.is_number() || !h.is_number() || i.as_number() < 0 || h.as_number() < 0) return false;
	out.index = static_cast<size_t>(i.as_number());
	out.hash = static_cast<uint32_t>(h.as_number());
	return true;
}

Json place_json(const ViewPlace& p) {
	Json out = Json::object();
	out.set("follow", Json(p.following));
	if (!p.following) {
		out.set("top", ref_json(p.top));
		out.set("dy", Json(static_cast<double>(p.dy)));
	}
	if (!p.cards.empty()) {
		Json cards = Json::array();
		for (const auto& [ref, collapsed] : p.cards) {
			Json c = ref_json(ref);
			c.push(Json(collapsed ? 1 : 0));
			cards.push(std::move(c));
		}
		out.set("cards", std::move(cards));
	}
	if (!p.turns.empty()) {
		Json turns = Json::array();
		for (const BlockRef& t : p.turns) turns.push(ref_json(t));
		out.set("turns", std::move(turns));
	}
	if (!p.groups.empty()) {
		Json groups = Json::array();
		for (const std::string& g : p.groups) groups.push(Json(g));
		out.set("groups", std::move(groups));
	}
	if (p.selection) {
		Json sel = Json::array();
		sel.push(Json(static_cast<unsigned long long>(p.sel_from.index)));
		sel.push(Json(static_cast<unsigned long long>(p.sel_from.hash)));
		sel.push(Json(static_cast<unsigned long long>(p.sel_from_offset)));
		sel.push(Json(static_cast<unsigned long long>(p.sel_to.index)));
		sel.push(Json(static_cast<unsigned long long>(p.sel_to.hash)));
		sel.push(Json(static_cast<unsigned long long>(p.sel_to_offset)));
		out.set("sel", std::move(sel));
	}
	return out;
}

ViewPlace place_from(const Json& j) {
	ViewPlace p;
	if (!j.is_object()) return p;
	p.following = j["follow"].as_bool(true);
	if (!p.following && !ref_from(j["top"], 0, p.top)) p.following = true;
	if (!p.following) p.dy = static_cast<float>(j["dy"].as_number(0.0));
	if (const Json& cards = j["cards"]; cards.is_array()) {
		for (const Json& c : cards.items()) {
			BlockRef r;
			if (ref_from(c, 0, r) && c.size() >= 3) p.cards.emplace_back(r, c.items()[2].as_number(0) != 0);
		}
	}
	if (const Json& turns = j["turns"]; turns.is_array()) {
		for (const Json& t : turns.items()) {
			BlockRef r;
			if (ref_from(t, 0, r)) p.turns.push_back(r);
		}
	}
	if (const Json& groups = j["groups"]; groups.is_array()) {
		for (const Json& g : groups.items()) {
			if (g.is_string() && !g.as_string().empty()) p.groups.push_back(g.as_string());
		}
	}
	if (const Json& sel = j["sel"]; sel.is_array() && sel.size() >= 6) {
		if (ref_from(sel, 0, p.sel_from) && ref_from(sel, 3, p.sel_to) && sel.items()[2].is_number() && sel.items()[5].is_number()) {
			p.selection = true;
			p.sel_from_offset = static_cast<size_t>(std::max(0.0, sel.items()[2].as_number()));
			p.sel_to_offset = static_cast<size_t>(std::max(0.0, sel.items()[5].as_number()));
		}
	}
	return p;
}

} // namespace

bool ViewPlace::empty() const { return following && cards.empty() && turns.empty() && groups.empty() && !selection; }

bool ViewState::text_empty() const {
	return blank(draft) && std::all_of(queued.begin(), queued.end(), [](const std::string& q) { return blank(q); });
}

bool ViewState::empty() const { return text_empty() && place.empty(); }

std::string view_state_json(const ViewState& state) {
	Json queued = Json::array();
	for (const std::string& q : state.queued) {
		if (!blank(q)) queued.push(Json(q));
	}
	Json out = Json::object();
	out.set("draft", Json(state.draft));
	out.set("queued", std::move(queued));
	if (!state.place.empty()) out.set("place", place_json(state.place));
	return out.dump();
}

std::optional<ViewState> parse_view_state(std::string_view text) {
	const std::optional<Json> json = Json::parse(text);
	if (!json || !json->is_object()) return std::nullopt;
	ViewState state;
	state.draft = (*json)["draft"].as_string_or("");
	if (const Json& queued = (*json)["queued"]; queued.is_array()) {
		for (const Json& q : queued.items()) {
			if (q.is_string() && !blank(q.as_string())) state.queued.push_back(q.as_string());
		}
	}
	state.place = place_from((*json)["place"]);
	return state;
}

std::string view_state_composer_text(const ViewState& state) {
	std::string out = blank(state.draft) ? std::string() : state.draft;
	for (const std::string& q : state.queued) {
		if (blank(q)) continue;
		if (!out.empty()) out += "\n\n";
		out += q;
	}
	return out;
}

fs::path view_state_file(const fs::path& config_dir, const std::string& key) {
	if (key.empty() || key.find_first_of("/\\") != std::string::npos || key == "." || key == "..") return {};
	return config_dir / "session-view" / (key + ".json");
}

bool save_view_state(const fs::path& file, const ViewState& state) {
	if (file.empty()) return false;
	std::error_code ec;
	if (state.empty()) {
		fs::remove(file, ec);
		return true;
	}
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, view_state_json(state));
}

std::optional<ViewState> take_view_state(const fs::path& file) {
	if (file.empty()) return std::nullopt;
	std::string text;
	if (!files::read(file, text)) return std::nullopt;
	std::error_code ec;
	fs::remove(file, ec);
	std::optional<ViewState> state = parse_view_state(text);
	if (!state || state->empty()) return std::nullopt;
	return state;
}

} // namespace ed::session
