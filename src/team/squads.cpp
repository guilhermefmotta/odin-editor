#include "team/squads.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cctype>

namespace ed::team {

namespace {

std::string trimmed(std::string_view text) {
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
	while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
	return std::string(text);
}

Json strings(const std::vector<std::string>& list) {
	Json out = Json::array();
	for (const std::string& s : list) out.push(Json(s));
	return out;
}

std::vector<std::string> strings_of(const Json& j) {
	std::vector<std::string> out;
	for (const Json& item : j.items())
		if (!item.as_string().empty() && std::find(out.begin(), out.end(), item.as_string()) == out.end()) out.push_back(item.as_string());
	return out;
}

} // namespace

std::string squad_id(std::string_view name) {
	std::string out;
	bool dash = false;
	for (char c : name) {
		const unsigned char u = static_cast<unsigned char>(c);
		if (std::isalnum(u)) {
			if (dash && !out.empty()) out += '-';
			out += static_cast<char>(std::tolower(u));
			dash = false;
		} else {
			dash = true;
		}
	}
	return out.empty() ? std::string("team") : out;
}

const Squad* Squads::find(std::string_view id) const {
	const auto it = std::find_if(list.begin(), list.end(), [&](const Squad& s) { return s.id == id; });
	return it == list.end() ? nullptr : &*it;
}

Squad* Squads::find(std::string_view id) { return const_cast<Squad*>(static_cast<const Squads*>(this)->find(id)); }

const Squad* Squads::current() const { return active.empty() ? nullptr : find(active); }

Squad& Squads::add(std::string_view name) {
	Squad s;
	s.name = trimmed(name);
	if (s.name.empty()) s.name = "Team";
	const std::string base = squad_id(s.name);
	s.id = base;
	for (int n = 2; find(s.id); ++n) s.id = base + "-" + std::to_string(n);
	list.push_back(std::move(s));
	return list.back();
}

bool Squads::remove(std::string_view id) {
	const auto it = std::find_if(list.begin(), list.end(), [&](const Squad& s) { return s.id == id; });
	if (it == list.end()) return false;
	if (active == id) active.clear();
	list.erase(it);
	return true;
}

bool Squads::rename(std::string_view id, std::string_view name) {
	Squad* s = find(id);
	const std::string n = trimmed(name);
	if (!s || n.empty()) return false;
	s->name = n; // its id stays: sessions and flows name it
	return true;
}

bool Squads::select(std::string_view id) {
	if (id.empty()) {
		active.clear();
		return true;
	}
	if (!find(id)) return false;
	active = std::string(id);
	return true;
}

bool in_squad(const Squad* squad, std::string_view bot_id, bool orchestrator) {
	if (!squad || orchestrator) return true;
	return std::find(squad->bots.begin(), squad->bots.end(), bot_id) != squad->bots.end();
}

bool squad_skill(const Squad* squad, std::string_view skill) {
	if (!squad || squad->skills.empty()) return true;
	return std::find(squad->skills.begin(), squad->skills.end(), skill) != squad->skills.end();
}

std::string squad_title(const Squad* squad) {
	if (!squad) return "Team & Bots";
	return "Team & Bots (" + squad->name + ")";
}

std::string squads_json(const Squads& squads) {
	Json list = Json::array();
	for (const Squad& s : squads.list) {
		Json one = Json::object({ { "id", s.id }, { "name", s.name }, { "bots", strings(s.bots) } });
		if (!s.skills.empty()) one.set("skills", strings(s.skills));
		if (!s.workflow.empty()) one.set("workflow", Json(s.workflow));
		list.push(std::move(one));
	}
	Json out = Json::object({ { "active", squads.active }, { "teams", std::move(list) } });
	return out.dump();
}

std::optional<Squads> parse_squads(std::string_view json) {
	const auto j = Json::parse(json);
	if (!j || !j->is_object()) return std::nullopt;
	Squads out;
	for (const Json& t : (*j)["teams"].items()) {
		Squad s;
		s.name = trimmed(t["name"].as_string());
		s.id = t["id"].as_string().empty() ? squad_id(s.name) : t["id"].as_string();
		if (s.name.empty()) s.name = s.id;
		if (out.find(s.id)) continue; // a duplicate: the first one wins
		s.bots = strings_of(t["bots"]);
		s.skills = strings_of(t["skills"]);
		s.workflow = t["workflow"].as_string();
		out.list.push_back(std::move(s));
	}
	out.select((*j)["active"].as_string()); // a team since deleted: none active
	return out;
}

} // namespace ed::team
