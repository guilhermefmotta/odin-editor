#include "git/git_model.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <unordered_map>

namespace ed::gitmodel {

namespace {

// splits on a separator; the last piece is kept even when empty
std::vector<std::string_view> split(std::string_view text, char separator) {
	std::vector<std::string_view> parts;
	size_t start = 0;
	for (;;) {
		const size_t end = text.find(separator, start);
		if (end == std::string_view::npos) {
			parts.push_back(text.substr(start));
			return parts;
		}
		parts.push_back(text.substr(start, end - start));
		start = end + 1;
	}
}

// the rest of a record after `fields` space-separated fields
std::string_view after_fields(std::string_view record, int fields) {
	size_t pos = 0;
	for (int i = 0; i < fields; ++i) {
		pos = record.find(' ', pos);
		if (pos == std::string_view::npos) return {};
		++pos;
	}
	return record.substr(pos);
}

bool starts_with(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

} // namespace

char StatusEntry::badge() const {
	switch (kind) {
	case EntryKind::Unmerged: return 'C';
	case EntryKind::Untracked: return 'U';
	case EntryKind::Ignored: return 0;
	default: break;
	}
	if (index == 'A') return 'A';
	if (index == 'D' || worktree == 'D') return 'D';
	return 'M';
}

int RepoStatus::count_conflicts() const {
	return static_cast<int>(std::count_if(entries.begin(), entries.end(), [](const StatusEntry& e) { return e.conflicted(); }));
}

int RepoStatus::count_staged() const {
	return static_cast<int>(std::count_if(entries.begin(), entries.end(), [](const StatusEntry& e) { return e.staged(); }));
}

RepoStatus parse_status_v2(std::string_view output) {
	RepoStatus status;
	const auto records = split(output, '\0');
	for (size_t i = 0; i < records.size(); ++i) {
		const std::string_view r = records[i];
		if (r.empty()) continue;
		if (starts_with(r, "# branch.head ")) {
			status.branch = std::string(r.substr(14));
		} else if (starts_with(r, "# branch.upstream ")) {
			status.upstream = std::string(r.substr(18));
		} else if (starts_with(r, "# branch.ab ")) {
			// "+A -B"
			const auto parts = split(r.substr(12), ' ');
			if (parts.size() == 2) {
				status.ahead = std::atoi(std::string(parts[0].substr(1)).c_str());
				status.behind = std::atoi(std::string(parts[1].substr(1)).c_str());
			}
		} else if (r[0] == '1' || r[0] == '2' || r[0] == 'u') {
			if (r.size() < 4) continue;
			StatusEntry e;
			e.index = r[2];
			e.worktree = r[3];
			if (r[0] == '1') {
				e.path = std::string(after_fields(r, 8));
			} else if (r[0] == '2') {
				e.kind = EntryKind::Renamed;
				e.path = std::string(after_fields(r, 9));
				// with -z the original path is the next record
				if (i + 1 < records.size()) e.orig_path = std::string(records[++i]);
			} else {
				e.kind = EntryKind::Unmerged;
				e.path = std::string(after_fields(r, 10));
			}
			if (!e.path.empty()) status.entries.push_back(std::move(e));
		} else if (r[0] == '?' || r[0] == '!') {
			StatusEntry e;
			e.kind = r[0] == '?' ? EntryKind::Untracked : EntryKind::Ignored;
			e.index = e.worktree = r[0];
			e.path = std::string(r.size() > 2 ? r.substr(2) : std::string_view());
			if (!e.path.empty() && e.path.back() == '/') e.path.pop_back(); // an untracked folder
			if (!e.path.empty()) status.entries.push_back(std::move(e));
		}
	}
	return status;
}

std::vector<Commit> parse_log(std::string_view output) {
	std::vector<Commit> commits;
	for (std::string_view record : split(output, '\x1e')) {
		record = trim(record);
		while (!record.empty() && (record.front() == '\n' || record.front() == '\r')) record.remove_prefix(1);
		if (record.empty()) continue;
		const auto f = split(record, '\x1f');
		if (f.size() < 4) continue;
		commits.push_back({ std::string(f[0]), std::string(f[1]), std::string(f[2]), std::string(f[3]) });
	}
	return commits;
}

std::vector<Branch> parse_branches(std::string_view output) {
	std::vector<Branch> branches;
	for (std::string_view line : split(output, '\n')) {
		line = trim(line);
		if (line.empty()) continue;
		const auto f = split(line, '\x1f');
		std::string_view ref = f[0];
		Branch b;
		b.current = f.size() > 1 && trim(f[1]) == "*";
		if (starts_with(ref, "refs/heads/")) {
			b.name = std::string(ref.substr(11));
		} else if (starts_with(ref, "refs/remotes/")) {
			b.name = std::string(ref.substr(13));
			b.remote = true;
			if (b.name.size() >= 5 && b.name.compare(b.name.size() - 5, 5, "/HEAD") == 0) continue;
		} else {
			continue;
		}
		branches.push_back(std::move(b));
	}
	return branches;
}

std::vector<ConflictBlock> parse_conflicts(std::string_view content) {
	enum class State { None, Ours, Base, Theirs };
	std::vector<ConflictBlock> blocks;
	State state = State::None;
	ConflictBlock current;
	size_t pos = 0;
	int line_number = 0;
	while (pos < content.size()) {
		size_t nl = content.find('\n', pos);
		const size_t line_end = nl == std::string_view::npos ? content.size() : nl;
		const size_t next = nl == std::string_view::npos ? content.size() : nl + 1;
		std::string_view line = content.substr(pos, line_end - pos);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

		if (state == State::None && starts_with(line, "<<<<<<<")) {
			current = {};
			current.start = pos;
			current.line = line_number;
			current.ours_label = std::string(trim(line.substr(7)));
			state = State::Ours;
		} else if (state == State::Ours && starts_with(line, "|||||||")) {
			state = State::Base;
			current.has_base = true;
		} else if ((state == State::Ours || state == State::Base) && starts_with(line, "=======")) {
			state = State::Theirs;
		} else if (state == State::Theirs && starts_with(line, ">>>>>>>")) {
			current.theirs_label = std::string(trim(line.substr(7)));
			current.end = next;
			blocks.push_back(std::move(current));
			state = State::None;
		} else if (state == State::Ours) {
			current.ours.emplace_back(line);
		} else if (state == State::Theirs) {
			current.theirs.emplace_back(line);
		} else if (state == State::Base) {
			current.base.emplace_back(line);
		}
		pos = next;
		++line_number;
	}
	return blocks;
}

std::string resolve_conflicts(std::string_view content, const std::vector<ConflictBlock>& blocks,
	const std::vector<Resolution>& resolutions, std::string_view newline) {
	std::string out;
	out.reserve(content.size());
	size_t pos = 0;
	auto append_lines = [&](const std::vector<std::string>& lines) {
		for (const auto& l : lines) {
			out += l;
			out += newline;
		}
	};
	for (size_t i = 0; i < blocks.size(); ++i) {
		const ConflictBlock& b = blocks[i];
		out.append(content.substr(pos, b.start - pos));
		const Resolution r = i < resolutions.size() ? resolutions[i] : Resolution::None;
		switch (r) {
		case Resolution::Ours: append_lines(b.ours); break;
		case Resolution::Theirs: append_lines(b.theirs); break;
		case Resolution::Both:
			append_lines(b.ours);
			append_lines(b.theirs);
			break;
		case Resolution::Base: append_lines(b.base); break;
		case Resolution::None: out.append(content.substr(b.start, b.end - b.start)); break;
		}
		pos = b.end;
	}
	out.append(content.substr(pos));
	return out;
}

std::optional<BlameLine> parse_blame_line(std::string_view output) {
	BlameLine blame;
	long long time = 0;
	bool first = true;
	for (std::string_view line : split(output, '\n')) {
		if (first) {
			blame.hash = std::string(line.substr(0, std::min<size_t>(8, line.find(' '))));
			first = false;
		} else if (starts_with(line, "author ")) {
			blame.author = std::string(line.substr(7));
		} else if (starts_with(line, "author-time ")) {
			time = std::atoll(std::string(line.substr(12)).c_str());
		} else if (starts_with(line, "summary ")) {
			blame.summary = std::string(line.substr(8));
		}
	}
	if (blame.hash.empty()) return std::nullopt;
	if (time > 0) {
		const std::time_t t = static_cast<std::time_t>(time);
		char buffer[32];
		if (std::tm* tm = std::localtime(&t)) {
			std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", tm);
			blame.date = buffer;
		}
	}
	return blame;
}

// ---------------------------------------------------------------------------
//  History graph
// ---------------------------------------------------------------------------

std::vector<GraphCommit> parse_graph_log(std::string_view output) {
	std::vector<GraphCommit> commits;
	for (std::string_view record : split(output, '\x1e')) {
		while (!record.empty() && (record.front() == '\n' || record.front() == '\r')) record.remove_prefix(1);
		if (record.empty()) continue;
		const auto f = split(record, '\x1f');
		if (f.size() < 7) continue;
		GraphCommit c;
		c.hash = std::string(f[0]);
		for (std::string_view p : split(f[1], ' ')) {
			if (!p.empty()) c.parents.emplace_back(p);
		}
		c.short_hash = std::string(f[2]);
		c.refs = std::string(f[3]);
		c.author = std::string(f[4]);
		c.when = std::string(f[5]);
		c.subject = std::string(f[6]);
		commits.push_back(std::move(c));
	}
	return commits;
}

std::vector<GraphRow> layout_graph(const std::vector<GraphCommit>& commits) {
	std::vector<GraphRow> rows;
	rows.reserve(commits.size());
	// lanes[i]: the hash lane i waits for ("" = free); colors[i]: its color
	std::vector<std::string> lanes;
	std::vector<int> colors;
	int next_color = 0;
	auto find_lane = [&](const std::string& hash) {
		for (size_t i = 0; i < lanes.size(); ++i) {
			if (lanes[i] == hash) return static_cast<int>(i);
		}
		return -1;
	};
	auto free_lane = [&]() {
		for (size_t i = 0; i < lanes.size(); ++i) {
			if (lanes[i].empty()) return static_cast<int>(i);
		}
		lanes.emplace_back();
		colors.push_back(0);
		return static_cast<int>(lanes.size() - 1);
	};
	for (const GraphCommit& c : commits) {
		GraphRow row;
		int lane = find_lane(c.hash);
		if (lane < 0) {
			lane = free_lane(); // a branch tip: a new lane
			lanes[static_cast<size_t>(lane)] = c.hash;
			colors[static_cast<size_t>(lane)] = next_color++;
		}
		row.lane = lane;
		row.color = colors[static_cast<size_t>(lane)];
		// top half: every lane comes down; the ones waiting for this commit join the dot
		for (size_t i = 0; i < lanes.size(); ++i) {
			if (lanes[i].empty()) continue;
			const bool joins = lanes[i] == c.hash;
			row.upper.push_back({ static_cast<int>(i), joins ? lane : static_cast<int>(i), colors[i] });
			if (joins && static_cast<int>(i) != lane) lanes[i].clear(); // merged into the dot's lane
		}
		// the dot's lane continues with the first parent; other parents get a lane
		std::vector<int> fresh; // lanes opened by this merge: they start at the dot
		if (c.parents.empty()) {
			lanes[static_cast<size_t>(lane)].clear();
		} else {
			lanes[static_cast<size_t>(lane)] = c.parents.front();
			for (size_t p = 1; p < c.parents.size(); ++p) {
				int target = find_lane(c.parents[p]);
				if (target < 0) {
					target = free_lane();
					fresh.push_back(target);
					lanes[static_cast<size_t>(target)] = c.parents[p];
					colors[static_cast<size_t>(target)] = next_color++;
				}
				row.lower.push_back({ -1, target, colors[static_cast<size_t>(target)] });
			}
		}
		// bottom half: the lanes still waiting go down; the dot's own continues
		for (size_t i = 0; i < lanes.size(); ++i) {
			if (lanes[i].empty()) continue;
			if (static_cast<int>(i) == lane) row.lower.push_back({ -1, lane, colors[i] });
			else {
				if (std::find(fresh.begin(), fresh.end(), static_cast<int>(i)) == fresh.end()) row.lower.push_back({ static_cast<int>(i), static_cast<int>(i), colors[i] });
			}
		}
		while (!lanes.empty() && lanes.back().empty()) {
			lanes.pop_back();
			colors.pop_back();
		}
		int width = lane + 1;
		for (const auto& e : row.upper) width = std::max({ width, e.from_lane + 1, e.to_lane + 1 });
		for (const auto& e : row.lower) width = std::max({ width, e.from_lane + 1, e.to_lane + 1 });
		row.width = width;
		rows.push_back(std::move(row));
	}
	return rows;
}

// ---------------------------------------------------------------------------
//  Stashes and tags
// ---------------------------------------------------------------------------

std::vector<Stash> parse_stashes(std::string_view output) {
	std::vector<Stash> stashes;
	for (std::string_view line : split(output, '\n')) {
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		if (line.empty()) continue;
		const auto f = split(line, '\x1f');
		if (f.size() < 3) continue;
		stashes.push_back({ std::string(f[0]), std::string(f[1]), std::string(f[2]) });
	}
	return stashes;
}

std::vector<Tag> parse_tags(std::string_view output) {
	std::vector<Tag> tags;
	for (std::string_view line : split(output, '\n')) {
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		if (line.empty()) continue;
		const auto f = split(line, '\x1f');
		if (f.size() < 4) continue;
		tags.push_back({ std::string(f[0]), std::string(f[2]), std::string(f[3]), f[1] == "tag" });
	}
	return tags;
}

// ---------------------------------------------------------------------------
//  Blame of a whole file
// ---------------------------------------------------------------------------

FileBlame parse_blame(std::string_view output) {
	FileBlame blame;
	std::unordered_map<std::string_view, uint32_t> index; // views into `output`
	uint32_t current = 0;
	size_t start = 0;
	while (start < output.size()) {
		size_t end = output.find('\n', start);
		if (end == std::string_view::npos) end = output.size();
		const std::string_view line = output.substr(start, end - start);
		start = end + 1;
		if (line.empty()) continue;
		if (line.front() == '\t') continue; // the content of the line
		if (line.size() >= 41 && line[40] == ' ') {
			bool hex = true;
			for (size_t i = 0; i < 40 && hex; ++i) hex = std::isxdigit(static_cast<unsigned char>(line[i])) != 0;
			if (hex) {
				// "<hash> <orig line> <final line> [<count>]": a header
				const std::string_view hash = line.substr(0, 40);
				const auto it = index.find(hash);
				if (it == index.end()) {
					current = static_cast<uint32_t>(blame.commits.size());
					index.emplace(hash, current);
					blame.commits.push_back({ std::string(hash), {}, {}, 0 });
				} else {
					current = it->second;
				}
				const auto f = split(line, ' ');
				if (f.size() >= 3) {
					const int final_line = std::atoi(std::string(f[2]).c_str()) - 1;
					if (final_line >= 0) {
						if (blame.line_commit.size() <= static_cast<size_t>(final_line)) blame.line_commit.resize(static_cast<size_t>(final_line) + 1, 0);
						blame.line_commit[static_cast<size_t>(final_line)] = current;
					}
				}
				continue;
			}
		}
		if (blame.commits.empty()) continue;
		BlameEntry& e = blame.commits[current];
		if (starts_with(line, "author ")) e.author = std::string(line.substr(7));
		else if (starts_with(line, "author-time ")) e.time = std::atoll(std::string(line.substr(12)).c_str());
		else if (starts_with(line, "summary ")) e.summary = std::string(line.substr(8));
	}
	return blame;
}

} // namespace ed::gitmodel

namespace ed::gitmodel {

std::string conflict_kind(const StatusEntry& e) {
	const std::string xy{ e.index, e.worktree };
	if (xy == "UU") return "both modified";
	if (xy == "AA") return "both added";
	if (xy == "DU") return "deleted by us";
	if (xy == "UD") return "deleted by them";
	if (xy == "AU") return "added by us";
	if (xy == "UA") return "added by them";
	if (xy == "DD") return "both deleted";
	return "conflict";
}

bool conflict_is_deletion(const StatusEntry& e) {
	return e.conflicted() && (e.index == 'D' || e.worktree == 'D');
}

namespace {

std::string first_line_of(std::string_view text) {
	const size_t nl = text.find_first_of("\r\n");
	std::string out(text.substr(0, nl));
	while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
	return out;
}

int to_int(const std::optional<std::string>& text) {
	if (!text) return 0;
	int n = 0;
	for (char c : *text) {
		if (c < '0' || c > '9') break;
		n = n * 10 + (c - '0');
	}
	return n;
}

std::string short_ref(std::string ref) {
	for (const char* prefix : { "refs/heads/", "refs/remotes/", "refs/tags/" }) {
		if (ref.starts_with(prefix)) return ref.substr(std::string_view(prefix).size());
	}
	return ref;
}

} // namespace

std::string merge_source(std::string_view msg) {
	const std::string line = first_line_of(msg);
	// Merge branch 'develop' into x / Merge remote-tracking branch 'origin/develop' / Merge tag 'v1' / Merge commit 'abc'
	const size_t q = line.find('\'');
	if (line.starts_with("Merge ") && q != std::string::npos) {
		const size_t end = line.find('\'', q + 1);
		if (end != std::string::npos) return line.substr(q + 1, end - q - 1);
	}
	return {};
}

Operation detect_operation(const std::function<std::optional<std::string>(std::string_view name)>& read) {
	Operation op;
	auto text = [&](std::string_view name) {
		const auto t = read(name);
		return t ? first_line_of(*t) : std::string();
	};
	if (const auto dir = read("rebase-merge/head-name"); dir || read("rebase-merge/msgnum")) {
		op.kind = Operation::Kind::Rebase;
		op.head_name = short_ref(text("rebase-merge/head-name"));
		op.head_sha = text("rebase-merge/onto");
		op.step = to_int(read("rebase-merge/msgnum"));
		op.total = to_int(read("rebase-merge/end"));
	} else if (read("rebase-apply/next") && !read("rebase-apply/applying")) {
		op.kind = Operation::Kind::Rebase;
		op.head_name = short_ref(text("rebase-apply/head-name"));
		op.head_sha = text("rebase-apply/onto");
		op.step = to_int(read("rebase-apply/next"));
		op.total = to_int(read("rebase-apply/last"));
	} else if (const auto merge = read("MERGE_HEAD")) {
		op.kind = Operation::Kind::Merge;
		op.head_sha = first_line_of(*merge);
	} else if (const auto pick = read("CHERRY_PICK_HEAD")) {
		op.kind = Operation::Kind::CherryPick;
		op.head_sha = first_line_of(*pick);
	} else if (const auto revert = read("REVERT_HEAD")) {
		op.kind = Operation::Kind::Revert;
		op.head_sha = first_line_of(*revert);
	}
	if (op.kind == Operation::Kind::None) return op;
	if (const auto msg = read("MERGE_MSG")) op.message = *msg;
	if (op.kind == Operation::Kind::Merge) op.incoming = merge_source(op.message);
	if (op.incoming.empty() && op.head_sha.size() >= 7) op.incoming = op.head_sha.substr(0, 7);
	return op;
}

const char* operation_verb(Operation::Kind kind) {
	switch (kind) {
	case Operation::Kind::Merge: return "merge";
	case Operation::Kind::Rebase: return "rebase";
	case Operation::Kind::CherryPick: return "cherry-pick";
	case Operation::Kind::Revert: return "revert";
	case Operation::Kind::None: break;
	}
	return "";
}

std::string describe_operation(const Operation& op, std::string_view branch, int conflicts) {
	std::string out;
	const std::string here = branch.empty() ? std::string("HEAD") : std::string(branch);
	switch (op.kind) {
	case Operation::Kind::Merge: out = "Merging " + (op.incoming.empty() ? std::string("a branch") : op.incoming) + " \xE2\x86\x92 " + here; break;
	case Operation::Kind::Rebase:
		out = "Rebasing " + (op.head_name.empty() ? here : op.head_name) + (op.incoming.empty() ? std::string() : " onto " + op.incoming);
		if (op.total > 0) out += " \xC2\xB7 " + std::to_string(op.step) + "/" + std::to_string(op.total);
		break;
	case Operation::Kind::CherryPick: out = "Cherry-picking " + op.incoming + " onto " + here; break;
	case Operation::Kind::Revert: out = "Reverting " + op.incoming + " on " + here; break;
	case Operation::Kind::None: out = "Conflicts on " + here; break;
	}
	if (conflicts > 0) out += " \xC2\xB7 " + std::to_string(conflicts) + (conflicts == 1 ? " conflict" : " conflicts");
	else if (op.active()) out += " \xC2\xB7 resolved, ready to continue";
	return out;
}

} // namespace ed::gitmodel
