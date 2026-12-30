#include "flow/worktree_runs.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::flow::wtruns {

Run* Registry::find(std::string_view name) {
	for (Run& r : runs)
		if (r.name == name) return &r;
	return nullptr;
}
const Run* Registry::find(std::string_view name) const { return const_cast<Registry*>(this)->find(name); }

std::string_view state_name(State s) {
	switch (s) {
	case State::Running: return "running";
	case State::Ready: return "ready";
	case State::Applied: return "applied";
	case State::Discarded: return "discarded";
	case State::Kept: return "kept";
	}
	return "running";
}

std::optional<State> state_of(std::string_view name) {
	for (State s : { State::Running, State::Ready, State::Applied, State::Discarded, State::Kept })
		if (state_name(s) == name) return s;
	return std::nullopt;
}

void upsert(Registry& reg, Run run) {
	if (run.name.empty()) return;
	if (Run* r = reg.find(run.name)) *r = std::move(run);
	else reg.runs.push_back(std::move(run));
}

std::vector<const Run*> open_runs(const Registry& reg, std::string_view workspace) {
	std::vector<const Run*> out;
	for (const Run& r : reg.runs)
		if (r.state == State::Running || r.state == State::Ready || r.state == State::Kept) out.push_back(&r);
	std::stable_sort(out.begin(), out.end(), [&](const Run* a, const Run* b) {
		const bool ma = !workspace.empty() && a->workspace == workspace, mb = !workspace.empty() && b->workspace == workspace;
		if (ma != mb) return ma;
		return a->created > b->created;
	});
	return out;
}

std::vector<const Run*> group_runs(const Registry& reg, std::string_view group) {
	std::vector<const Run*> out;
	for (const Run& r : reg.runs)
		if (!group.empty() && r.group == group) out.push_back(&r);
	return out;
}

Registry merge(const Registry& base, const Registry& mine, const Registry& disk) {
	Registry out;
	for (const Run& d : disk.runs) {
		const Run *m = mine.find(d.name), *b = base.find(d.name);
		if (!m && b) continue; // taken out here
		out.runs.push_back(m && (!b || !(*m == *b)) ? *m : d);
	}
	for (const Run& m : mine.runs) {
		if (disk.find(m.name)) continue;
		const Run* b = base.find(m.name);
		if (!b || !(m == *b)) out.runs.push_back(m); // (in `base`, unchanged here, not in the file: another window took it out)
	}
	std::stable_sort(out.runs.begin(), out.runs.end(), [](const Run& a, const Run& b) { return a.created < b.created; });
	return out;
}

size_t prune(Registry& reg, int64_t now, int64_t max_age_ms) {
	const size_t before = reg.runs.size();
	std::erase_if(reg.runs, [&](const Run& r) { return (r.state == State::Applied || (r.state == State::Discarded && r.ref.empty())) && now - r.created > max_age_ms; });
	return before - reg.runs.size();
}

std::vector<std::string> refs_to_prune(std::vector<KeptRef> refs, int64_t now_s, int keep_days, int keep_max) {
	std::stable_sort(refs.begin(), refs.end(), [](const KeptRef& a, const KeptRef& b) { return a.time > b.time; });
	std::vector<std::string> out;
	const int64_t oldest = now_s - static_cast<int64_t>(keep_days < 1 ? 1 : keep_days) * 24 * 3600;
	for (size_t i = 0; i < refs.size(); ++i)
		if (refs[i].time < oldest || static_cast<int64_t>(i) >= static_cast<int64_t>(keep_max < 1 ? 1 : keep_max)) out.push_back(refs[i].name);
	return out;
}

std::vector<const Run*> kept_runs(const Registry& reg) {
	std::vector<const Run*> out;
	for (const Run& r : reg.runs)
		if (r.state == State::Discarded && !r.ref.empty()) out.push_back(&r);
	std::stable_sort(out.begin(), out.end(), [](const Run* a, const Run* b) { return a->created > b->created; });
	return out;
}

std::string keep_ref(std::string_view name) { return "refs/odin/worktrees/" + std::string(name); }

std::string worktree_name(std::string_view delegation, int64_t now) {
	std::string out = "bot-";
	for (char c : delegation) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' ? c : '-';
	return out + "-" + std::to_string(now);
}

std::string ready_line(const Run& run, size_t files) {
	std::string line = std::format("\xF0\x9F\x8C\xBF _{} changes ({} file{}) wait in its worktree, not in your folder yet:_ `{}`\n"
								   "[Apply changes](odin-review:wt-apply:{}) \xC2\xB7 [Show diff](odin-review:wt-diff:{}) \xC2\xB7 [Discard](odin-review:wt-discard:{})",
		run.kind.empty() || run.bot.empty() ? std::string("Its") : run.bot + "'s", files, files == 1 ? "" : "s", run.top, run.name, run.name, run.name);
	if (run.kind == "lane") line += std::format(" \xC2\xB7 [Compare](odin-review:wt-compare:{})", run.name);
	return line;
}

std::vector<std::string> patch_files(std::string_view patch) {
	std::vector<std::string> out;
	size_t at = 0;
	while ((at = patch.find("diff --git a/", at)) != std::string_view::npos) {
		if (at > 0 && patch[at - 1] != '\n') {
			at += 4;
			continue;
		}
		const size_t eol = std::min(patch.find('\n', at), patch.size());
		const std::string_view line = patch.substr(at, eol - at);
		const size_t b = line.rfind(" b/");
		if (b != std::string_view::npos) {
			std::string f(line.substr(b + 3));
			if (std::find(out.begin(), out.end(), f) == out.end()) out.push_back(std::move(f));
		}
		at = eol;
	}
	return out;
}

Isolate isolate_choice(std::string_view setting, bool git, bool chosen, bool overlap) {
	if (!git) return Isolate::No; // a folder that is no repository: the claims keep the bots apart
	if (chosen || setting == "always") return Isolate::Yes;
	if (setting == "never") return Isolate::No;
	return overlap ? Isolate::Ask : Isolate::No;
}

Json to_json(const Registry& reg) {
	Json runs = Json::array();
	for (const Run& r : reg.runs) {
		Json files = Json::array();
		for (const std::string& f : r.files) files.push(Json(f));
		Json one = Json::object({ { "name", r.name }, { "top", r.top }, { "path", r.path }, { "base", r.base }, { "cwd", r.cwd }, { "caller", r.caller },
			{ "workspace", r.workspace }, { "bot", r.bot }, { "task", r.task }, { "state", std::string(state_name(r.state)) }, { "files", std::move(files) },
			{ "created", static_cast<long long>(r.created) } });
		if (!r.ref.empty()) one.set("ref", Json(r.ref));
		if (!r.session.empty()) one.set("session", Json(r.session));
		if (!r.teammate.empty()) one.set("teammate", Json(r.teammate));
		if (!r.kind.empty()) one.set("kind", Json(r.kind));
		if (!r.group.empty()) one.set("group", Json(r.group));
		if (!r.engine.empty()) one.set("engine", Json(r.engine));
		if (r.pid > 0) one.set("pid", Json(static_cast<long long>(r.pid)));
		runs.push(std::move(one));
	}
	return Json::object({ { "version", 1 }, { "runs", std::move(runs) } });
}

std::optional<Registry> parse(std::string_view text, const std::function<bool(int64_t)>& alive) {
	const std::optional<Json> j = Json::parse(text);
	if (!j || !j->is_object() || !(*j)["runs"].is_array()) return std::nullopt;
	Registry reg;
	for (const Json& x : (*j)["runs"].items()) {
		if (!x.is_object() || x["name"].as_string().empty() || x["top"].as_string().empty()) continue;
		Run r;
		r.name = x["name"].as_string();
		r.top = x["top"].as_string();
		r.path = x["path"].as_string_or(r.top);
		r.base = x["base"].as_string();
		r.cwd = x["cwd"].as_string();
		r.caller = x["caller"].as_string();
		r.workspace = x["workspace"].as_string();
		r.bot = x["bot"].as_string();
		r.task = x["task"].as_string();
		r.state = state_of(x["state"].as_string()).value_or(State::Kept);
		// running when Odin stopped: its bot is gone, its worktree waits for the user
		r.pid = static_cast<int64_t>(x["pid"].as_number());
		if (r.state == State::Running && !(alive && r.pid > 0 && alive(r.pid))) {
			r.state = State::Kept;
			r.pid = 0;
		}
		for (const Json& f : x["files"].items())
			if (f.is_string()) r.files.push_back(f.as_string());
		r.created = static_cast<int64_t>(x["created"].as_number());
		r.ref = x["ref"].as_string();
		r.session = x["session"].as_string();
		r.teammate = x["teammate"].as_string();
		r.kind = x["kind"].as_string();
		r.group = x["group"].as_string();
		r.engine = x["engine"].as_string();
		upsert(reg, std::move(r));
	}
	return reg;
}

} // namespace ed::flow::wtruns
