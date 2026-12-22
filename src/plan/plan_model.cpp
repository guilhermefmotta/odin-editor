#include "plan/plan_model.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>

namespace ed::plan {

namespace {

std::vector<std::string_view> split_lines(std::string_view text) {
	std::vector<std::string_view> out;
	size_t at = 0;
	while (at < text.size()) {
		size_t nl = text.find('\n', at);
		if (nl == std::string_view::npos) nl = text.size();
		std::string_view line = text.substr(at, nl - at);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		out.push_back(line);
		at = nl + 1;
	}
	return out;
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string one_line(std::string_view s, size_t max) {
	std::string out;
	for (char c : s) {
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
		if (c == ' ' && !out.empty() && out.back() == ' ') continue;
		out += c;
	}
	out = std::string(trim(out));
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut; // not inside a UTF-8 sequence
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

std::string generic(std::string_view p) {
	std::string out(p);
	std::replace(out.begin(), out.end(), '\\', '/');
	return out;
}

// `path` below `cwd`: relative; else as is
std::string shown_path(std::string_view path, std::string_view cwd) {
	std::string p = generic(path), c = generic(cwd);
	while (!c.empty() && c.back() == '/') c.pop_back();
	if (!c.empty() && p.size() > c.size() + 1 && p.compare(0, c.size(), c) == 0 && p[c.size()] == '/') return p.substr(c.size() + 1);
	return p;
}

std::string absolute(std::string_view path, std::string_view cwd) {
	std::string p = generic(path);
	if (p.empty()) return p;
	const bool abs = p.front() == '/' || (p.size() > 2 && p[1] == ':' && p[2] == '/');
	if (abs || cwd.empty()) return p;
	std::string c = generic(cwd);
	while (!c.empty() && c.back() == '/') c.pop_back();
	if (p.starts_with("./")) p = p.substr(2);
	return c + "/" + p;
}

// a heading line: its level and text (0: not one)
int heading_of(std::string_view line, std::string& text) {
	size_t n = 0;
	while (n < line.size() && line[n] == '#') ++n;
	if (n == 0 || n > 6) return 0;
	if (n < line.size() && line[n] != ' ' && line[n] != '\t') return 0;
	std::string_view rest = trim(line.substr(n));
	while (!rest.empty() && rest.back() == '#') rest.remove_suffix(1); // closing #s
	text = std::string(trim(rest));
	return static_cast<int>(n);
}

bool fence(std::string_view line) {
	const std::string_view t = trim(line);
	return t.starts_with("```") || t.starts_with("~~~");
}

std::string_view basename(std::string_view p) {
	const size_t slash = p.find_last_of('/');
	return slash == std::string_view::npos ? p : p.substr(slash + 1);
}

} // namespace

// ---------------------------------------------------------------------------
//  Sections
// ---------------------------------------------------------------------------

std::vector<Section> parse_sections(std::string_view markdown) {
	const std::vector<std::string_view> lines = split_lines(markdown);
	std::vector<Section> out;
	bool in_fence = false;
	Section pre;
	pre.line_begin = 0;
	bool pre_text = false;
	for (size_t i = 0; i < lines.size(); ++i) {
		const std::string_view line = lines[i];
		if (fence(line)) in_fence = !in_fence;
		std::string text;
		const int level = in_fence ? 0 : heading_of(line, text);
		if (level > 0) {
			if (!out.empty()) out.back().line_end = static_cast<int>(i);
			else if (pre_text) {
				pre.line_end = static_cast<int>(i);
				out.push_back(pre);
			}
			Section s;
			s.heading = text;
			s.level = level;
			s.line_begin = static_cast<int>(i);
			out.push_back(std::move(s));
		} else if (out.empty() && !trim(line).empty()) {
			pre_text = true;
		}
	}
	if (out.empty() && pre_text) out.push_back(pre);
	if (!out.empty()) out.back().line_end = static_cast<int>(lines.size());
	for (Section& s : out) {
		for (int i = s.line_begin; i < s.line_end && i < static_cast<int>(lines.size()); ++i) {
			s.body.append(lines[static_cast<size_t>(i)]);
			s.body += '\n';
		}
	}
	return out;
}

int section_at_line(const std::vector<Section>& sections, int line) {
	int found = -1;
	for (size_t i = 0; i < sections.size(); ++i) {
		if (line >= sections[i].line_begin && line < sections[i].line_end) found = static_cast<int>(i);
	}
	return found;
}

std::string normalize_heading(std::string_view heading) {
	std::string out;
	for (char c : heading) {
		const unsigned char u = static_cast<unsigned char>(c);
		if (std::isalnum(u) || u >= 0x80) out += static_cast<char>(std::tolower(u));
		else if (!out.empty() && out.back() != ' ') out += ' ';
	}
	while (!out.empty() && out.back() == ' ') out.pop_back();
	// "2 rollout", "step 2 rollout", "phase 1 x": the numbering goes
	auto drop_word = [&](std::string_view word) {
		if (out.starts_with(word) && (out.size() == word.size() || out[word.size()] == ' ')) out = out.substr(std::min(out.size(), word.size() + 1));
	};
	drop_word("step");
	drop_word("phase");
	drop_word("part");
	size_t digits = 0;
	while (digits < out.size() && std::isdigit(static_cast<unsigned char>(out[digits]))) ++digits;
	if (digits > 0 && (digits == out.size() || out[digits] == ' ')) out = out.substr(std::min(out.size(), digits + 1));
	return out;
}

int find_section(const std::vector<Section>& sections, std::string_view name) {
	const std::string want = normalize_heading(name);
	if (want.empty()) return -1;
	if (want == "overview" || want == "general" || want == "whole plan") {
		for (size_t i = 0; i < sections.size(); ++i)
			if (sections[i].heading.empty()) return static_cast<int>(i);
	}
	for (size_t i = 0; i < sections.size(); ++i)
		if (normalize_heading(sections[i].heading) == want) return static_cast<int>(i);
	int best = -1;
	size_t best_len = 0;
	for (size_t i = 0; i < sections.size(); ++i) {
		const std::string h = normalize_heading(sections[i].heading);
		if (h.empty()) continue;
		if (h.find(want) != std::string::npos || want.find(h) != std::string::npos) {
			const size_t len = std::min(h.size(), want.size());
			if (len > best_len) {
				best = static_cast<int>(i);
				best_len = len;
			}
		}
	}
	return best;
}

std::string plan_title(std::string_view markdown, std::string_view fallback) {
	std::string first_heading, first_line;
	bool in_fence = false;
	for (std::string_view line : split_lines(markdown)) {
		if (fence(line)) in_fence = !in_fence;
		std::string text;
		const int level = in_fence ? 0 : heading_of(line, text);
		if (level == 1 && !text.empty()) return one_line(text, 80);
		if (level > 0 && first_heading.empty()) first_heading = text;
		if (level == 0 && first_line.empty() && !trim(line).empty() && !in_fence) first_line = std::string(trim(line));
	}
	if (!first_heading.empty()) return one_line(first_heading, 80);
	if (!first_line.empty()) return one_line(first_line, 80);
	return std::string(fallback);
}

// ---------------------------------------------------------------------------
//  Diff
// ---------------------------------------------------------------------------

std::vector<DiffLine> diff_lines(std::string_view a, std::string_view b) {
	const std::vector<std::string_view> x = split_lines(a), y = split_lines(b);
	size_t pre = 0;
	while (pre < x.size() && pre < y.size() && x[pre] == y[pre]) ++pre;
	size_t suf = 0;
	while (suf < x.size() - pre && suf < y.size() - pre && x[x.size() - 1 - suf] == y[y.size() - 1 - suf]) ++suf;
	std::vector<DiffLine> out;
	for (size_t i = 0; i < pre; ++i) out.push_back({ ' ', std::string(x[i]) });
	const size_t n = x.size() - pre - suf, m = y.size() - pre - suf;
	if (n * m > 4'000'000) {
		// too big to align: the middle replaced as a whole
		for (size_t i = 0; i < n; ++i) out.push_back({ '-', std::string(x[pre + i]) });
		for (size_t j = 0; j < m; ++j) out.push_back({ '+', std::string(y[pre + j]) });
	} else {
		// LCS table on the middle
		std::vector<uint32_t> t((n + 1) * (m + 1), 0);
		auto at = [&](size_t i, size_t j) -> uint32_t& { return t[i * (m + 1) + j]; };
		for (size_t i = n; i-- > 0;)
			for (size_t j = m; j-- > 0;)
				at(i, j) = x[pre + i] == y[pre + j] ? at(i + 1, j + 1) + 1 : std::max(at(i + 1, j), at(i, j + 1));
		size_t i = 0, j = 0;
		while (i < n || j < m) {
			if (i < n && j < m && x[pre + i] == y[pre + j]) {
				out.push_back({ ' ', std::string(x[pre + i]) });
				++i, ++j;
			} else if (j < m && (i == n || at(i, j + 1) > at(i + 1, j))) {
				out.push_back({ '+', std::string(y[pre + j]) });
				++j;
			} else {
				out.push_back({ '-', std::string(x[pre + i]) });
				++i;
			}
		}
	}
	for (size_t k = 0; k < suf; ++k) out.push_back({ ' ', std::string(x[x.size() - suf + k]) });
	return out;
}

std::string unified_diff(std::string_view a, std::string_view b, std::string_view a_name, std::string_view b_name, int context, size_t max_lines) {
	const std::vector<DiffLine> d = diff_lines(a, b);
	if (std::all_of(d.begin(), d.end(), [](const DiffLine& l) { return l.op == ' '; })) return {};
	const int ctx = std::max(0, context);
	// which lines are shown: the changes and `ctx` lines around them
	std::vector<bool> show(d.size(), false);
	for (size_t i = 0; i < d.size(); ++i) {
		if (d[i].op == ' ') continue;
		const size_t from = i >= static_cast<size_t>(ctx) ? i - static_cast<size_t>(ctx) : 0;
		const size_t to = std::min(d.size(), i + static_cast<size_t>(ctx) + 1);
		for (size_t k = from; k < to; ++k) show[k] = true;
	}
	std::string out = std::format("--- {}\n+++ {}\n", a_name, b_name);
	size_t lines = 0, dropped = 0;
	int aline = 1, bline = 1; // the next line's numbers
	size_t i = 0;
	while (i < d.size()) {
		if (!show[i]) {
			if (d[i].op != '+') ++aline;
			if (d[i].op != '-') ++bline;
			++i;
			continue;
		}
		size_t end = i;
		while (end < d.size() && show[end]) ++end;
		int an = 0, bn = 0;
		for (size_t k = i; k < end; ++k) {
			if (d[k].op != '+') ++an;
			if (d[k].op != '-') ++bn;
		}
		const std::string head = std::format("@@ -{},{} +{},{} @@\n", an ? aline : aline - 1, an, bn ? bline : bline - 1, bn);
		if (lines < max_lines) {
			out += head;
			++lines;
		}
		for (size_t k = i; k < end; ++k) {
			if (lines < max_lines) {
				out += d[k].op;
				out += d[k].text;
				out += '\n';
				++lines;
			} else {
				++dropped;
			}
		}
		aline += an;
		bline += bn;
		i = end;
	}
	if (dropped) out += std::format("\xE2\x80\xA6 {} more line{}\n", dropped, dropped == 1 ? "" : "s");
	return out;
}

bool same_text(std::string_view a, std::string_view b) {
	auto norm = [](std::string_view s) {
		std::string out;
		for (std::string_view line : split_lines(s)) {
			while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
			out.append(line);
			out += '\n';
		}
		while (!out.empty() && (out.back() == '\n')) out.pop_back();
		return out;
	};
	return norm(a) == norm(b);
}

std::string diff_stat(std::string_view a, std::string_view b) {
	size_t add = 0, del = 0;
	for (const DiffLine& l : diff_lines(a, b)) {
		if (l.op == '+') ++add;
		else if (l.op == '-') ++del;
	}
	return std::format("+{} \xE2\x88\x92{}", add, del);
}

// ---------------------------------------------------------------------------
//  Trail
// ---------------------------------------------------------------------------

std::vector<TrailItem> build_trail(const std::vector<Step>& steps, std::string_view cwd) {
	std::vector<TrailItem> out;
	int plans = 0;
	for (const Step& s : steps) {
		if (s.kind == Step::Kind::Text) continue;
		if (s.kind == Step::Kind::User) {
			if (s.text.empty() || is_review_message(s.text)) continue;
			TrailItem it;
			it.kind = TrailItem::Kind::User;
			it.title = "You: " + one_line(s.text, 110);
			it.block = s.block;
			out.push_back(std::move(it));
			continue;
		}
		const Json input = Json::parse(s.input_json).value_or(Json::object());
		TrailItem it;
		it.block = s.block;
		it.failed = s.failed;
		const std::string& t = s.tool;
		auto file_of = [&]() -> std::string {
			for (const char* key : { "file_path", "path", "notebook_path" })
				if (const std::string& p = input[key].as_string(); !p.empty()) return absolute(p, cwd);
			return {};
		};
		if (s.kind == Step::Kind::Approval) {
			// a card: only the plan's own (its answer) and a question asked of the user
			if (t == "ExitPlanMode" && !out.empty() && out.back().kind == TrailItem::Kind::Plan && !s.result.empty())
				out.back().detail = one_line(s.result, 160);
			continue;
		}
		if (t == "Read" || t == "NotebookRead") {
			it.kind = TrailItem::Kind::Read;
			it.path = file_of();
			it.title = "Read " + shown_path(it.path, cwd);
			if (input["offset"].is_number()) it.title += std::format(":{}", input["offset"].as_int());
		} else if (t == "LS") {
			it.kind = TrailItem::Kind::Read;
			it.path = file_of();
			it.title = "List " + shown_path(it.path, cwd);
		} else if (t == "Grep") {
			it.kind = TrailItem::Kind::Search;
			it.pattern = input["pattern"].as_string();
			it.title = "Search \"" + one_line(it.pattern, 60) + "\"";
			if (const std::string& p = input["path"].as_string(); !p.empty()) {
				it.path = absolute(p, cwd);
				it.title += " in " + shown_path(it.path, cwd);
			} else if (const std::string& g = input["glob"].as_string(); !g.empty()) {
				it.title += " in " + g;
			}
			it.detail = one_line(s.result, 140);
		} else if (t == "Glob") {
			it.kind = TrailItem::Kind::Search;
			it.pattern = input["pattern"].as_string();
			it.title = "Find " + one_line(it.pattern, 70);
			if (const std::string& p = input["path"].as_string(); !p.empty()) {
				it.path = absolute(p, cwd);
				it.title += " in " + shown_path(it.path, cwd);
			}
			it.detail = one_line(s.result, 140);
		} else if (t == "Bash" || t == "BashOutput") {
			it.kind = TrailItem::Kind::Command;
			it.title = one_line(input["command"].as_string().empty() ? input["description"].as_string() : input["command"].as_string(), 110);
			it.detail = one_line(s.result, 140);
		} else if (t == "WebFetch") {
			it.kind = TrailItem::Kind::Web;
			it.title = "Fetch " + one_line(input["url"].as_string(), 90);
		} else if (t == "WebSearch") {
			it.kind = TrailItem::Kind::Web;
			it.title = "Search the web: " + one_line(input["query"].as_string(), 90);
		} else if (t == "AskUserQuestion") {
			it.kind = TrailItem::Kind::Question;
			std::string qs;
			for (const Json& q : input["questions"].items()) qs += (qs.empty() ? "" : " / ") + q["question"].as_string();
			it.title = "Asked you: " + one_line(qs, 110);
			it.detail = one_line(s.result, 160);
		} else if (t == "Task" || t == "Agent") {
			const std::string type = input["subagent_type"].as_string();
			const std::string ltype = lower(type);
			const std::string desc = input["description"].as_string();
			it.kind = ltype.find("review") != std::string::npos || lower(desc).find("review") != std::string::npos ? TrailItem::Kind::Review
																												   : TrailItem::Kind::Subagent;
			it.title = (type.empty() ? std::string("Agent") : type) + ": " + one_line(desc, 90);
			it.detail = one_line(s.result, 160);
		} else if (t == "ExitPlanMode") {
			it.kind = TrailItem::Kind::Plan;
			it.title = std::format("Proposed the plan (v{})", ++plans);
		} else if (t == "Write" || t == "Edit" || t == "MultiEdit" || t == "NotebookEdit") {
			it.kind = TrailItem::Kind::Edit;
			it.path = file_of();
			it.title = (t == "Write" ? "Wrote " : "Edited ") + shown_path(it.path, cwd);
		} else if (t == "TodoWrite" || t == "TaskCreate" || t == "TaskUpdate" || t == "TaskList" || t.empty()) {
			continue;
		} else {
			it.kind = TrailItem::Kind::Other;
			std::string shown = t;
			if (t.starts_with("mcp__")) shown = t.substr(t.rfind("__") + 2);
			it.title = shown;
			it.path = file_of();
			if (!it.path.empty()) it.title += " " + shown_path(it.path, cwd);
			it.detail = one_line(s.result, 120);
		}
		if (!s.agent.empty() && it.kind != TrailItem::Kind::Subagent && it.kind != TrailItem::Kind::Review) it.title = s.agent + " \xC2\xB7 " + it.title;
		out.push_back(std::move(it));
	}
	return out;
}

const char* trail_kind_word(TrailItem::Kind kind) {
	switch (kind) {
	case TrailItem::Kind::Read: return "Read";
	case TrailItem::Kind::Search: return "Search";
	case TrailItem::Kind::Command: return "Command";
	case TrailItem::Kind::Web: return "Web";
	case TrailItem::Kind::Question: return "Question";
	case TrailItem::Kind::Subagent: return "Subagent";
	case TrailItem::Kind::Review: return "Review";
	case TrailItem::Kind::Plan: return "Plan";
	case TrailItem::Kind::Edit: return "Edit";
	case TrailItem::Kind::User: return "You";
	case TrailItem::Kind::Other: return "Tool";
	}
	return "";
}

std::vector<std::string> trail_files(const std::vector<TrailItem>& trail) {
	std::vector<std::string> out;
	std::set<std::string> seen;
	for (const TrailItem& it : trail) {
		if (it.path.empty() || it.failed) continue;
		if (it.kind != TrailItem::Kind::Read && it.kind != TrailItem::Kind::Search) continue;
		if (seen.insert(it.path).second) out.push_back(it.path);
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Evidence
// ---------------------------------------------------------------------------

std::vector<std::string> mentioned_paths(std::string_view text) {
	std::vector<std::string> out;
	std::set<std::string> seen;
	auto consider = [&](std::string_view tok) {
		tok = trim(tok);
		while (!tok.empty() && std::string_view("([{<\"'*").find(tok.front()) != std::string_view::npos) tok.remove_prefix(1);
		while (!tok.empty() && std::string_view(")]}>\"'.,;:!?*").find(tok.back()) != std::string_view::npos) tok.remove_suffix(1);
		if (tok.find("://") != std::string_view::npos || tok.size() < 3) return;
		// a line / column after it: src/x.cpp:12, x.cpp:12:3, x.cpp#L12
		std::string t(tok);
		if (const size_t hash = t.find("#L"); hash != std::string::npos) t = t.substr(0, hash);
		while (true) {
			const size_t colon = t.rfind(':');
			if (colon == std::string::npos || colon + 1 >= t.size() ||
				!std::all_of(t.begin() + static_cast<long>(colon) + 1, t.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '-'; }))
				break;
			t = t.substr(0, colon);
		}
		if (t.starts_with("./")) t = t.substr(2);
		if (t.empty() || t.find(' ') != std::string::npos) return;
		// a file: an extension of 1..6 letters / digits after a dot that is not the first char, or a path with '/'
		const std::string_view base = basename(t);
		const size_t dot = base.rfind('.');
		bool ext = dot != std::string_view::npos && dot > 0 && dot + 1 < base.size() && base.size() - dot - 1 <= 6;
		if (ext) {
			for (size_t k = dot + 1; k < base.size(); ++k)
				if (!std::isalnum(static_cast<unsigned char>(base[k]))) ext = false;
			// "e.g", "i.e", version numbers "1.2"
			if (std::all_of(base.begin(), base.begin() + static_cast<long>(dot), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) ext = false;
			if (std::none_of(base.begin() + static_cast<long>(dot) + 1, base.end(), [](char c) { return std::isalpha(static_cast<unsigned char>(c)); }))
				ext = false; // v1.2
			if (base.size() - dot - 1 == 1 && std::isalpha(static_cast<unsigned char>(base[dot + 1])) && dot == 1) ext = false; // e.g
		}
		const bool has_slash = t.find('/') != std::string::npos && t != "/" && !t.ends_with("/");
		bool path_chars = std::all_of(t.begin(), t.end(), [](char c) {
			const unsigned char u = static_cast<unsigned char>(c);
			return std::isalnum(u) || u >= 0x80 || std::string_view("/._-@+~").find(c) != std::string_view::npos;
		});
		if (!path_chars) return;
		// no extension: a folder path counts only with a slash inside, starting with a letter (src/plan)
		if (!ext && !(has_slash && std::isalpha(static_cast<unsigned char>(t.front())))) return;
		if (seen.insert(t).second) out.push_back(t);
	};
	// `code spans` first (they may hold spaces around), then words
	size_t at = 0;
	std::string rest;
	rest.reserve(text.size());
	while (at < text.size()) {
		if (text[at] == '`') {
			const size_t end = text.find('`', at + 1);
			if (end == std::string_view::npos) {
				rest += text.substr(at);
				break;
			}
			consider(text.substr(at + 1, end - at - 1));
			rest += ' ';
			at = end + 1;
			continue;
		}
		rest += text[at++];
	}
	size_t i = 0;
	while (i < rest.size()) {
		while (i < rest.size() && std::isspace(static_cast<unsigned char>(rest[i]))) ++i;
		size_t j = i;
		while (j < rest.size() && !std::isspace(static_cast<unsigned char>(rest[j]))) ++j;
		if (j > i) consider(std::string_view(rest).substr(i, j - i));
		i = j;
	}
	return out;
}

bool mention_matches(std::string_view mention, std::string_view file, std::string_view cwd) {
	const std::string m = generic(mention);
	const std::string f = generic(file);
	if (m.empty() || f.empty()) return false;
	if (f == m || f == absolute(m, cwd)) return true;
	if (f.size() > m.size() && f.ends_with(m) && f[f.size() - m.size() - 1] == '/') return true; // a suffix of the path
	// a folder the planner listed / searched in, named by the plan (or a file inside a folder it read)
	if (m.size() > f.size() && m.starts_with(f) && m[f.size()] == '/') return false;
	if (const std::string rel = shown_path(f, cwd); !rel.empty() && rel.size() < m.size() && m.starts_with(rel) && m[rel.size()] == '/') return false;
	return false;
}

std::vector<Evidence> link_evidence(const std::vector<Section>& sections, const std::vector<TrailItem>& trail, std::string_view cwd) {
	const std::vector<std::string> files = trail_files(trail);
	std::vector<std::string> patterns;
	for (const TrailItem& it : trail)
		if (it.kind == TrailItem::Kind::Search && it.pattern.size() >= 4 && !it.failed) patterns.push_back(it.pattern);
	std::vector<Evidence> out;
	for (size_t i = 0; i < sections.size(); ++i) {
		Evidence e;
		e.section = static_cast<int>(i);
		for (const std::string& m : mentioned_paths(sections[i].body)) {
			bool matched = false;
			for (const std::string& f : files) {
				if (!mention_matches(m, f, cwd)) continue;
				matched = true;
				if (std::find(e.files.begin(), e.files.end(), f) == e.files.end()) e.files.push_back(f);
			}
			if (!matched) e.unread.push_back(m);
		}
		const std::string body = lower(sections[i].body);
		for (const std::string& p : patterns) {
			// a literal pattern (regex characters aside) the section mentions
			std::string lit;
			for (char c : p)
				if (std::string_view("\\^$.*+?()[]{}|").find(c) == std::string_view::npos) lit += c;
			if (lit.size() >= 4 && body.find(lower(lit)) != std::string::npos && std::find(e.searches.begin(), e.searches.end(), p) == e.searches.end())
				e.searches.push_back(p);
		}
		out.push_back(std::move(e));
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Sources
// ---------------------------------------------------------------------------

bool is_plan_path(std::string_view path) {
	const std::string p = lower(generic(path));
	if (!p.ends_with(".md") && !p.ends_with(".markdown")) return false;
	const std::string base(basename(p));
	for (std::string_view dir : { "/plans/", "/planos/", "/.plans/", "/plan/", "/plano/" }) {
		if (p.find(dir) != std::string::npos) return true;
		if (p.starts_with(dir.substr(1))) return true;
	}
	if (base.starts_with("plan") || base.starts_with("plano")) return true; // plan.md, plan-x.md, plano-x.md, planning.md
	for (std::string_view suffix : { "-plan.md", "_plan.md", ".plan.md", "-plano.md", "_plano.md" })
		if (base.ends_with(suffix)) return true;
	return false;
}

std::string todos_markdown(const Json& todos, std::string_view title) {
	std::string out = std::format("# {}\n\n", title);
	for (const Json& t : todos.items()) {
		const std::string& status = t["status"].as_string();
		out += status == "completed" ? "- [x] " : "- [ ] ";
		out += one_line(t["content"].as_string(), 400);
		if (status == "in_progress") out += " *(in progress)*";
		out += '\n';
	}
	return out;
}

std::string todos_identity(const Json& todos) {
	std::string out;
	for (const Json& t : todos.items()) {
		out += t["content"].as_string();
		out += '\n';
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Messages
// ---------------------------------------------------------------------------

namespace {

std::string quote_block(std::string_view text, size_t max) {
	std::string q(text.substr(0, std::min(text.size(), max)));
	if (text.size() > max) q += "\xE2\x80\xA6";
	std::string out;
	for (std::string_view line : split_lines(q)) {
		out += "> ";
		out.append(line);
		out += '\n';
	}
	return out;
}

std::string ref_line(std::string_view ref) { return ref.empty() ? std::string() : std::format("\n(plan-review ref {})", ref); }

} // namespace

std::string question_message(const Ask& ask) {
	std::string out = std::format("[Plan Review] A question about your plan (v{})", ask.version);
	if (!ask.section.empty()) out += std::format(", section \"{}\"", ask.section);
	out += ":\n";
	if (!ask.quote.empty()) out += quote_block(ask.quote, 800);
	out += "\n" + std::string(trim(ask.question)) + "\n\n";
	out += "Answer briefly and concretely: say what you checked (files, commands) and what you assumed. If the plan should change, say "
		   "exactly how; do not rewrite the whole plan unless I ask.";
	out += ref_line(ask.ref);
	return out;
}

std::string grill_message(int version, const std::vector<std::string>& unverified, std::string_view ref) {
	std::string out = std::format("[Plan Review] Grill this plan (v{}) with me. Be critical of your own plan.\n\n", version);
	out += "Answer ONLY with a list, one item per line, in exactly this form:\n";
	out += "- [assumption|unverified|risk|missing|alternative|question] (Section: <the plan's heading it is about>) <one or two sentences>\n\n";
	out += "Cover: your weakest assumptions; claims you did not verify in the code";
	if (!unverified.empty()) {
		out += " (nothing you read supports these sections: ";
		for (size_t i = 0; i < unverified.size(); ++i) out += (i ? ", \"" : "\"") + unverified[i] + "\"";
		out += ")";
	}
	out += "; risks; missing steps; alternatives you rejected and why; open questions for me.";
	out += ref_line(ref);
	return out;
}

std::string apply_message(int version, std::string_view section, std::string_view what, std::string_view file, std::string_view ref) {
	std::string out = std::format("[Plan Review] Apply this to the plan (v{})", version);
	if (!section.empty()) out += std::format(", section \"{}\"", section);
	out += ":\n" + quote_block(what, 1500) + "\n";
	if (!file.empty()) out += std::format("Update the plan file {} with that change (rewrite that part, keep the rest).", file);
	else out += "Rewrite that part of the plan and present the whole updated plan again, the way you presented it before.";
	out += ref_line(ref);
	return out;
}

std::string edit_message(std::string_view from_label, std::string_view before, std::string_view after, std::string_view ref, size_t max_diff_lines) {
	const std::string diff = unified_diff(before, after, std::string("plan ") + std::string(from_label), "plan (edited by the user)", 2, max_diff_lines);
	std::string out = std::format("[Plan Review] The user edited the plan ({} \xE2\x86\x92 {}+edits):\n\n```diff\n{}```\n\n", from_label,
		from_label.substr(0, from_label.find('+')), diff);
	out += "Acknowledge the changes and update your plan, or tell me if something breaks.";
	out += ref_line(ref);
	return out;
}

std::string message_ref(std::string_view message) {
	const size_t at = message.rfind("(plan-review ref ");
	if (at == std::string_view::npos) return {};
	const size_t from = at + 17;
	const size_t end = message.find(')', from);
	if (end == std::string_view::npos) return {};
	return std::string(message.substr(from, end - from));
}

// ---------------------------------------------------------------------------
//  The grill's answer
// ---------------------------------------------------------------------------

namespace {

std::string normalize_kind(std::string_view k) {
	const std::string s = lower(trim(k));
	if (s.find("assum") != std::string::npos || s.find("weak") != std::string::npos) return "assumption";
	if (s.find("unverif") != std::string::npos || s.find("claim") != std::string::npos || s.find("evidence") != std::string::npos) return "unverified";
	if (s.find("risk") != std::string::npos) return "risk";
	if (s.find("missing") != std::string::npos || s.find("gap") != std::string::npos || s.find("step") != std::string::npos) return "missing";
	if (s.find("altern") != std::string::npos || s.find("option") != std::string::npos) return "alternative";
	if (s.find("question") != std::string::npos || s.find("open") != std::string::npos) return "question";
	return s.empty() ? std::string("question") : s;
}

} // namespace

std::vector<GrillItem> parse_grill(std::string_view answer) {
	std::vector<GrillItem> out;
	bool last_open = false;
	for (std::string_view raw : split_lines(answer)) {
		std::string_view line = trim(raw);
		if (line.empty()) {
			last_open = false;
			continue;
		}
		std::string_view body = line;
		bool bullet = false;
		if (body.starts_with("- ") || body.starts_with("* ") || body.starts_with("\xE2\x80\xA2 ")) {
			body = trim(body.substr(body.starts_with("\xE2\x80\xA2") ? 3 : 1));
			bullet = true;
		} else {
			size_t d = 0;
			while (d < body.size() && std::isdigit(static_cast<unsigned char>(body[d]))) ++d;
			if (d > 0 && d < body.size() && (body[d] == '.' || body[d] == ')')) {
				body = trim(body.substr(d + 1));
				bullet = true;
			}
		}
		// **[risk]** / [risk]
		std::string_view b = body;
		while (b.starts_with("*")) b.remove_prefix(1);
		if (bullet && b.starts_with("[")) {
			const size_t close = b.find(']');
			if (close != std::string_view::npos) {
				GrillItem item;
				item.kind = normalize_kind(b.substr(1, close - 1));
				std::string_view rest = trim(b.substr(close + 1));
				while (rest.starts_with("*")) rest = trim(rest.substr(1));
				if (rest.starts_with("(")) {
					const size_t end = rest.find(')');
					if (end != std::string_view::npos) {
						std::string_view sec = trim(rest.substr(1, end - 1));
						for (std::string_view prefix : { "Section:", "section:", "Section ", "section " })
							if (sec.starts_with(prefix)) sec = trim(sec.substr(prefix.size()));
						if (sec.size() >= 2 && (sec.front() == '"' || sec.front() == '\'') && sec.back() == sec.front()) sec = sec.substr(1, sec.size() - 2);
						item.section = std::string(sec);
						rest = trim(rest.substr(end + 1));
					}
				}
				while (rest.starts_with(":") || rest.starts_with("-") || rest.starts_with("\xE2\x80\x94")) rest = trim(rest.substr(rest.starts_with("\xE2\x80\x94") ? 3 : 1));
				item.text = std::string(rest);
				out.push_back(std::move(item));
				last_open = true;
				continue;
			}
		}
		if (last_open && !bullet && (raw.starts_with(" ") || raw.starts_with("\t"))) {
			out.back().text += " " + std::string(line);
			continue;
		}
		last_open = false;
	}
	return out;
}

std::string grill_kind_label(std::string_view kind) {
	if (kind == "assumption") return "Weak assumption";
	if (kind == "unverified") return "Unverified";
	if (kind == "risk") return "Risk";
	if (kind == "missing") return "Missing step";
	if (kind == "alternative") return "Alternative";
	if (kind == "question") return "Open question";
	if (kind.empty()) return "Question";
	std::string s(kind);
	s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
	return s;
}

// ---------------------------------------------------------------------------
//  The model
// ---------------------------------------------------------------------------

const char* source_word(Source source) {
	switch (source) {
	case Source::ExitPlanMode: return "plan mode";
	case Source::File: return "plan file";
	case Source::AcpPlan: return "plan";
	}
	return "plan";
}

const char* state_label(State state) {
	switch (state) {
	case State::Draft: return "Draft";
	case State::Waiting: return "Waiting for planner";
	case State::Updated: return "Updated";
	case State::Approved: return "Approved";
	}
	return "";
}

const Version* Plan::version(int n) const {
	for (const Version& v : versions)
		if (v.n == n) return &v;
	return nullptr;
}

bool Plan::add_version(std::string text, std::string origin, int64_t time, std::string tool_id) {
	if (!tool_id.empty()) {
		for (const Version& v : versions)
			if (v.tool_id == tool_id) return false;
	}
	if (!versions.empty() && same_text(versions.back().text, text)) return false;
	Version v;
	v.n = latest() + 1;
	v.text = std::move(text);
	v.origin = std::move(origin);
	v.time = time;
	v.tool_id = std::move(tool_id);
	known = v.text;
	known_label = std::format("v{}", v.n);
	versions.push_back(std::move(v));
	updated = time;
	if (title.empty() || title == "Plan") title = plan_title(versions.back().text);
	return true;
}

void Plan::told(std::string text) {
	known = std::move(text);
	known_label = std::format("v{}+edits", latest());
}

Thread& Plan::new_thread(std::string section, std::string quote, std::string kind, int version) {
	Thread t;
	t.id = std::format("t{}", ++thread_seq);
	t.section = std::move(section);
	t.quote = std::move(quote);
	t.kind = std::move(kind);
	t.version = version;
	threads.push_back(std::move(t));
	return threads.back();
}

Thread* Plan::thread(std::string_view id) {
	for (Thread& t : threads)
		if (t.id == id) return &t;
	return nullptr;
}

State Plan::state() const {
	if (std::any_of(threads.begin(), threads.end(), [](const Thread& t) { return t.waiting; })) return State::Waiting;
	if (unseen) return State::Updated;
	if (approved) return State::Approved;
	return State::Draft;
}

Json Plan::to_json() const {
	Json vs = Json::array();
	for (const Version& v : versions)
		vs.push(Json::object({ { "n", v.n }, { "text", v.text }, { "origin", v.origin }, { "time", static_cast<double>(v.time) }, { "tool_id", v.tool_id } }));
	Json ts = Json::array();
	for (const Thread& t : threads) {
		Json ms = Json::array();
		for (const Message& m : t.messages) ms.push(Json::object({ { "who", m.who }, { "text", m.text }, { "time", static_cast<double>(m.time) } }));
		ts.push(Json::object({ { "id", t.id }, { "section", t.section }, { "quote", t.quote }, { "kind", t.kind }, { "messages", std::move(ms) },
			{ "resolved", t.resolved }, { "waiting", t.waiting }, { "version", t.version } }));
	}
	return Json::object({ { "id", id }, { "session", session_key }, { "bot", bot }, { "engine", engine }, { "cwd", cwd }, { "title", title },
		{ "source", source == Source::File ? "file" : source == Source::AcpPlan ? "acp" : "exit_plan_mode" }, { "file", file },
		{ "versions", std::move(vs) }, { "threads", std::move(ts) }, { "known", known }, { "known_label", known_label }, { "notify", notify },
		{ "approved", approved }, { "unseen", unseen }, { "updated", static_cast<double>(updated) }, { "thread_seq", thread_seq } });
}

Plan Plan::from_json(const Json& j) {
	Plan p;
	p.id = j["id"].as_string();
	p.session_key = j["session"].as_string();
	p.bot = j["bot"].as_string();
	p.engine = j["engine"].as_string();
	p.cwd = j["cwd"].as_string();
	p.title = j["title"].as_string();
	const std::string& src = j["source"].as_string();
	p.source = src == "file" ? Source::File : src == "acp" ? Source::AcpPlan : Source::ExitPlanMode;
	p.file = j["file"].as_string();
	for (const Json& v : j["versions"].items()) {
		Version ver;
		ver.n = v["n"].as_int();
		ver.text = v["text"].as_string();
		ver.origin = v["origin"].as_string();
		ver.time = static_cast<int64_t>(v["time"].as_number());
		ver.tool_id = v["tool_id"].as_string();
		p.versions.push_back(std::move(ver));
	}
	for (const Json& t : j["threads"].items()) {
		Thread th;
		th.id = t["id"].as_string();
		th.section = t["section"].as_string();
		th.quote = t["quote"].as_string();
		th.kind = t["kind"].as_string();
		th.resolved = t["resolved"].as_bool();
		th.waiting = t["waiting"].as_bool();
		th.version = t["version"].as_int();
		for (const Json& m : t["messages"].items())
			th.messages.push_back({ m["who"].as_string(), m["text"].as_string(), static_cast<int64_t>(m["time"].as_number()) });
		p.threads.push_back(std::move(th));
	}
	p.known = j["known"].as_string();
	p.known_label = j["known_label"].as_string();
	p.notify = j["notify"].as_bool(true);
	p.approved = j["approved"].as_bool();
	p.unseen = j["unseen"].as_bool();
	p.updated = static_cast<int64_t>(j["updated"].as_number());
	p.thread_seq = j["thread_seq"].as_int();
	return p;
}

} // namespace ed::plan
