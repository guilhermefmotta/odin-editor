#include "ci/mr_new.hpp"

#include <algorithm>
#include <cctype>
#include <regex>
#include <system_error>

namespace ed::ci {

namespace {

std::string lower_of(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string trim(std::string_view v) {
	while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
	while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
	return std::string(v);
}

std::string joined(const std::vector<std::string>& items, char sep = ',') {
	std::string out;
	for (const std::string& i : items) {
		const std::string t = trim(i);
		if (t.empty()) continue;
		if (!out.empty()) out += sep;
		out += t;
	}
	return out;
}

std::string capitalized(std::string s) {
	if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
	return s;
}

std::string cut(std::string_view text, size_t max) {
	if (text.size() <= max) return std::string(text);
	return std::string(text.substr(0, max)) + "\n[...]";
}

bool is_md(const fs::path& p) { return lower_of(p.extension().string()) == ".md"; }

} // namespace

std::string ticket_of(std::string_view text) {
	static const std::regex re(R"((^|[^A-Za-z0-9])([A-Z][A-Z0-9]{1,9}-[0-9]{1,7})($|[^0-9]))");
	std::match_results<std::string_view::const_iterator> m;
	if (std::regex_search(text.begin(), text.end(), m, re)) return m[2].str();
	return {};
}

std::string title_from_branch(std::string_view branch) {
	std::string_view last = branch;
	if (const size_t slash = last.rfind('/'); slash != std::string_view::npos) last = last.substr(slash + 1);
	const std::string ticket = ticket_of(last);
	std::string rest(last);
	if (!ticket.empty()) {
		const size_t at = rest.find(ticket);
		rest.erase(at, ticket.size());
	}
	for (char& c : rest) {
		if (c == '-' || c == '_' || c == '.') c = ' ';
	}
	// spaces folded
	std::string words;
	for (char c : rest) {
		if (c == ' ' && (words.empty() || words.back() == ' ')) continue;
		words += c;
	}
	words = capitalized(trim(words));
	if (ticket.empty()) return words.empty() ? std::string(branch) : words;
	return words.empty() ? ticket : ticket + " " + words;
}

std::string default_title(std::string_view branch, std::string_view first_subject) {
	const std::string subject = trim(first_subject);
	if (subject.empty()) return title_from_branch(branch);
	const std::string ticket = ticket_of(branch);
	if (!ticket.empty() && subject.find(ticket) == std::string::npos) return ticket + " " + subject;
	return subject;
}

std::string template_name(const fs::path& file) {
	std::string n = file.stem().string();
	for (char& c : n) {
		if (c == '_') c = ' ';
	}
	return n;
}

std::vector<MrTemplate> find_templates(const fs::path& repo, Forge forge) {
	std::vector<MrTemplate> out;
	std::error_code ec;
	// a child of `dir` named `name` in any case
	auto child = [&](const fs::path& dir, std::string_view name) -> fs::path {
		if (!fs::is_directory(dir, ec)) return {};
		for (const auto& e : fs::directory_iterator(dir, ec)) {
			if (lower_of(e.path().filename().string()) == name) return e.path();
		}
		return {};
	};
	auto add_folder = [&](const fs::path& dir, bool prefer_default) {
		if (dir.empty() || !fs::is_directory(dir, ec)) return;
		for (const auto& e : fs::directory_iterator(dir, ec)) {
			if (!e.is_regular_file(ec) || !is_md(e.path())) continue;
			MrTemplate t{ template_name(e.path()), e.path(), prefer_default && lower_of(e.path().stem().string()) == "default" };
			out.push_back(std::move(t));
		}
	};
	if (forge != Forge::GitHub) add_folder(child(child(repo, ".gitlab"), "merge_request_templates"), true);
	if (forge != Forge::GitLab) {
		for (const fs::path& dir : { child(repo, ".github"), repo, child(repo, "docs") }) {
			if (dir.empty()) continue;
			if (const fs::path f = child(dir, "pull_request_template.md"); !f.empty() && fs::is_regular_file(f, ec)) out.push_back({ template_name(f), f, true });
			add_folder(child(dir, "pull_request_template"), false);
		}
	}
	std::sort(out.begin(), out.end(), [](const MrTemplate& a, const MrTemplate& b) {
		if (a.preferred != b.preferred) return a.preferred;
		return lower_of(a.name) < lower_of(b.name);
	});
	// the same file found twice (the repository's root on a case-insensitive disk)
	out.erase(std::unique(out.begin(), out.end(), [](const MrTemplate& a, const MrTemplate& b) { return a.path == b.path; }), out.end());
	return out;
}

std::vector<std::string> template_sections(std::string_view body) {
	std::vector<std::string> out;
	bool fence = false;
	size_t start = 0;
	while (start <= body.size()) {
		size_t end = body.find('\n', start);
		if (end == std::string_view::npos) end = body.size();
		const std::string line = trim(body.substr(start, end - start));
		if (line.starts_with("```")) fence = !fence;
		else if (!fence && line.starts_with("#")) {
			size_t i = 0;
			while (i < line.size() && line[i] == '#') ++i;
			if (i < line.size() && line[i] == ' ') {
				const std::string h = trim(std::string_view(line).substr(i));
				if (!h.empty()) out.push_back(h);
			}
		}
		start = end + 1;
	}
	return out;
}

std::string template_body(std::string_view text) {
	std::string out;
	size_t i = 0;
	while (i < text.size()) {
		const size_t open = text.find("<!--", i);
		if (open == std::string_view::npos) {
			out.append(text.substr(i));
			break;
		}
		out.append(text.substr(i, open - i));
		const size_t close = text.find("-->", open + 4);
		if (close == std::string_view::npos) break;
		i = close + 3;
	}
	// trailing spaces off each line, more than one blank line folded
	std::string folded;
	int blank = 0;
	size_t start = 0;
	while (start <= out.size()) {
		size_t end = out.find('\n', start);
		if (end == std::string::npos) end = out.size();
		std::string line = out.substr(start, end - start);
		while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) line.pop_back();
		if (line.empty()) {
			if (++blank <= 1 && !folded.empty()) folded += '\n';
		} else {
			blank = 0;
			folded += line + '\n';
		}
		start = end + 1;
	}
	return trim(folded) + (folded.empty() ? "" : "\n");
}

std::string choose_target(std::string_view default_branch, const std::vector<BaseCandidate>& candidates, std::string_view source) {
	const BaseCandidate* best = nullptr;
	for (const BaseCandidate& c : candidates) {
		if (c.name.empty() || c.name == source || c.ahead < 0) continue;
		if (!best || c.ahead < best->ahead || (c.ahead == best->ahead && c.name == default_branch && best->name != default_branch)) best = &c;
	}
	if (best) return best->name;
	if (!default_branch.empty() && default_branch != source) return std::string(default_branch);
	return "main";
}

std::vector<std::string> branch_names(std::string_view for_each_ref) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start < for_each_ref.size()) {
		size_t end = for_each_ref.find('\n', start);
		if (end == std::string_view::npos) end = for_each_ref.size();
		std::string ref = trim(for_each_ref.substr(start, end - start));
		start = end + 1;
		std::string name;
		if (ref.starts_with("refs/heads/")) name = ref.substr(11);
		else if (ref.starts_with("refs/remotes/")) {
			const std::string rest = ref.substr(13);
			const size_t slash = rest.find('/');
			if (slash == std::string::npos) continue;
			name = rest.substr(slash + 1);
		} else name = ref;
		if (name.empty() || name == "HEAD") continue;
		out.push_back(std::move(name));
	}
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}

std::vector<std::string> glab_create_args(const NewMr& mr, bool no_editor) {
	std::vector<std::string> a{ "mr", "create", "--source-branch", mr.source, "--target-branch", mr.target, "--title", mr.title, "--description", mr.description };
	if (mr.draft) a.push_back("--draft");
	if (const std::string r = joined(mr.reviewers); !r.empty()) a.insert(a.end(), { "--reviewer", r });
	if (const std::string r = joined(mr.assignees); !r.empty()) a.insert(a.end(), { "--assignee", r });
	if (const std::string r = joined(mr.labels); !r.empty()) a.insert(a.end(), { "--label", r });
	if (!trim(mr.milestone).empty()) a.insert(a.end(), { "--milestone", trim(mr.milestone) });
	if (mr.remove_source) a.push_back("--remove-source-branch");
	if (mr.squash) a.push_back("--squash-before-merge");
	a.push_back("--yes");
	if (no_editor) a.push_back("--no-editor");
	return a;
}

std::vector<std::string> glab_api_create_args(const NewMr& mr, std::string_view project_encoded, const std::string& description_file,
	const std::vector<long long>& reviewer_ids, const std::vector<long long>& assignee_ids) {
	std::vector<std::string> a{ "api", "--method", "POST", "projects/" + std::string(project_encoded) + "/merge_requests" };
	// -f: a string as it is (a title "123" or "@x" stays text); -F: typed, @file read
	auto raw = [&](const std::string& k, const std::string& v) { a.insert(a.end(), { "-f", k + "=" + v }); };
	auto typed = [&](const std::string& k, const std::string& v) { a.insert(a.end(), { "-F", k + "=" + v }); };
	raw("source_branch", mr.source);
	raw("target_branch", mr.target);
	raw("title", mr.draft && !mr.title.starts_with("Draft:") ? "Draft: " + mr.title : mr.title);
	typed("description", "@" + description_file);
	typed("remove_source_branch", mr.remove_source ? "true" : "false");
	typed("squash", mr.squash ? "true" : "false");
	if (const std::string l = joined(mr.labels); !l.empty()) raw("labels", l);
	for (long long id : reviewer_ids) typed("reviewer_ids[]", std::to_string(id));
	for (long long id : assignee_ids) typed("assignee_ids[]", std::to_string(id));
	return a;
}

bool glab_inline_ok(std::string_view description, std::string_view glab_path) {
	const std::string p = lower_of(glab_path);
	if (p.ends_with(".cmd") || p.ends_with(".bat")) return description.find_first_of("\r\n\"%^&|<>") == std::string_view::npos && description.size() < 4000;
	return description.size() < 24000; // CreateProcess: 32767 characters for the whole line
}

std::vector<std::string> gh_create_args(const NewMr& mr, const std::string& body_file, const std::vector<std::string>& repo) {
	std::vector<std::string> a{ "pr", "create", "--base", mr.target, "--head", mr.source, "--title", mr.title, "--body-file", body_file };
	if (mr.draft) a.push_back("--draft");
	if (const std::string r = joined(mr.reviewers); !r.empty()) a.insert(a.end(), { "--reviewer", r });
	if (const std::string r = joined(mr.assignees); !r.empty()) a.insert(a.end(), { "--assignee", r });
	if (const std::string r = joined(mr.labels); !r.empty()) a.insert(a.end(), { "--label", r });
	if (!trim(mr.milestone).empty()) a.insert(a.end(), { "--milestone", trim(mr.milestone) });
	a.insert(a.end(), repo.begin(), repo.end());
	return a;
}

bool unknown_flag(std::string_view error, std::string_view flag) {
	const std::string e = lower_of(error);
	return e.find("unknown flag") != std::string::npos && e.find(lower_of(flag)) != std::string::npos;
}

Created created_of(std::string_view output) {
	Created c;
	size_t at = 0;
	while (true) {
		size_t h = output.find("http", at);
		if (h == std::string_view::npos) break;
		if (output.substr(h).starts_with("https://") || output.substr(h).starts_with("http://")) {
			size_t end = h;
			while (end < output.size() && !std::isspace(static_cast<unsigned char>(output[end])) && output[end] != '"' && output[end] != '\'' && output[end] != '>') ++end;
			std::string url(output.substr(h, end - h));
			while (!url.empty() && (url.back() == '.' || url.back() == ',' || url.back() == ')')) url.pop_back();
			c.url = url;
			at = end;
		} else at = h + 4;
	}
	for (std::string_view key : { std::string_view("/merge_requests/"), std::string_view("/pull/") }) {
		const size_t k = c.url.rfind(key);
		if (k == std::string::npos) continue;
		c.iid = std::atoll(c.url.c_str() + k + key.size());
	}
	return c;
}

std::vector<Person> people_of(const Json& list) {
	std::vector<Person> out;
	for (const Json& u : list.items()) {
		Person p;
		p.login = u["username"].is_string() ? u["username"].as_string() : u["login"].as_string();
		if (p.login.empty()) continue;
		p.name = u["name"].as_string();
		p.avatar = u["avatar_url"].as_string();
		p.id = static_cast<long long>(u["id"].as_number());
		if (u["state"].is_string() && u["state"].as_string() != "active") continue; // blocked / deactivated
		if (std::any_of(out.begin(), out.end(), [&](const Person& o) { return o.login == p.login; })) continue;
		out.push_back(std::move(p));
	}
	return out;
}

std::string initials(std::string_view name_or_login) {
	std::string out;
	bool word = true;
	for (char c : name_or_login) {
		const bool alnum = std::isalnum(static_cast<unsigned char>(c)) != 0;
		if (alnum && word && out.size() < 2) out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		word = !alnum;
	}
	if (out.size() < 2) {
		// one word: its first two letters
		std::string letters;
		for (char c : name_or_login)
			if (std::isalnum(static_cast<unsigned char>(c)) && letters.size() < 2) letters += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		if (letters.size() > out.size()) out = letters;
	}
	return out.empty() ? std::string("?") : out;
}

std::vector<Person> filter_people(const std::vector<Person>& all, std::string_view query, size_t max) {
	const std::string q = lower_of(trim(query));
	std::vector<std::pair<int, const Person*>> scored;
	for (const Person& p : all) {
		const std::string login = lower_of(p.login), name = lower_of(p.name);
		int score = -1;
		if (q.empty()) score = 3;
		else if (login.starts_with(q)) score = 0;
		else if (name.starts_with(q) || name.find(" " + q) != std::string::npos) score = 1;
		else if (login.find(q) != std::string::npos || name.find(q) != std::string::npos) score = 2;
		if (score >= 0) scored.emplace_back(score, &p);
	}
	std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	std::vector<Person> out;
	for (const auto& [s, p] : scored) {
		if (out.size() >= max) break;
		out.push_back(*p);
	}
	return out;
}

std::vector<std::string> labels_of(const Json& list) {
	std::vector<std::string> out;
	for (const Json& l : list.items()) {
		const std::string n = l.is_string() ? l.as_string() : l["name"].as_string();
		if (!n.empty() && std::find(out.begin(), out.end(), n) == out.end()) out.push_back(n);
	}
	return out;
}

std::vector<std::string> milestones_of(const Json& list) {
	std::vector<std::string> out;
	for (const Json& m : list.items()) {
		const std::string t = m["title"].as_string();
		if (!t.empty()) out.push_back(t);
	}
	return out;
}

std::optional<MergeRequest> existing_mr(const Json& list, Forge forge) {
	const std::vector<MergeRequest> mrs = forge == Forge::GitHub ? gh_prs(list) : gl_mrs(list);
	for (const MergeRequest& m : mrs) {
		if (m.iid > 0 && (m.state.empty() || m.state == "opened" || m.state == "open")) return m;
	}
	return std::nullopt;
}

std::string ai_prompt(std::string_view branch, std::string_view target, std::string_view commits, std::string_view diffstat, std::string_view template_text) {
	std::string p = "Write the title and the description of a merge request of the branch `" + std::string(branch) + "` into `" + std::string(target) +
		"`. Base them only on the commits and the diff stat below; be factual and brief, no invented testing claims.\n\n";
	p += "Commits (newest first):\n" + cut(commits, 4000) + "\n\n";
	p += "Diff stat:\n" + cut(diffstat, 3000) + "\n\n";
	const std::string tpl = template_body(template_text);
	if (!tpl.empty()) p += "Fill this template: keep its section headings and order, put the content under each, drop its placeholder text:\n" + cut(tpl, 3000) + "\n\n";
	const std::string ticket = ticket_of(branch);
	p += "Answer exactly in this form, nothing before or after:\nTITLE: <one line, imperative, at most 72 characters" +
		(ticket.empty() ? std::string() : ", starting with " + ticket) + ">\n\n<the description in Markdown>\n";
	return p;
}

std::pair<std::string, std::string> parse_ai_reply(std::string_view reply) {
	std::string text = trim(reply);
	// a fence around the whole answer
	if (text.starts_with("```")) {
		const size_t nl = text.find('\n');
		text = nl == std::string::npos ? std::string() : text.substr(nl + 1);
		if (const size_t close = text.rfind("```"); close != std::string::npos && trim(std::string_view(text).substr(close + 3)).empty()) text = text.substr(0, close);
		text = trim(text);
	}
	std::string title, body;
	size_t start = 0;
	bool found = false;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		const std::string line = trim(std::string_view(text).substr(start, end - start));
		if (lower_of(line).starts_with("title:") || lower_of(line).starts_with("**title:**")) {
			title = trim(std::string_view(line).substr(line.find(':') + 1));
			if (title.starts_with("**")) title = trim(std::string_view(title).substr(2));
			body = end < text.size() ? trim(std::string_view(text).substr(end + 1)) : std::string();
			found = true;
			break;
		}
		start = end + 1;
	}
	if (!found) {
		const size_t nl = text.find('\n');
		title = trim(std::string_view(text).substr(0, nl));
		while (title.starts_with("#")) title.erase(0, 1);
		title = trim(title);
		body = nl == std::string::npos ? std::string() : trim(std::string_view(text).substr(nl + 1));
	}
	if (lower_of(body).starts_with("description:")) body = trim(std::string_view(body).substr(12));
	if (title.size() >= 2 && ((title.front() == '"' && title.back() == '"') || (title.front() == '`' && title.back() == '`'))) title = title.substr(1, title.size() - 2);
	return { title, body };
}

} // namespace ed::ci
