#include "workspace/workspace_manager_model.hpp"

#include "core/fuzzy.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

namespace ed::wsman {

uint64_t total(const Row& r) { return r.folder_bytes + r.worktree_bytes + r.session_bytes; }

Stage stage_of(const Row& r) {
	if (r.missing) return Stage::Missing;
	if (r.working > 0 || r.waiting > 0 || r.stuck > 0) return Stage::InProgress;
	if (r.unreviewed > 0) return Stage::InReview;
	if (r.sessions == 0 && r.open == 0 && r.changes == 0) return Stage::Todo;
	return Stage::Done;
}

std::string_view stage_label(Stage s) {
	switch (s) {
	case Stage::Todo: return "Todo";
	case Stage::InProgress: return "In progress";
	case Stage::InReview: return "In review";
	case Stage::Done: return "Done";
	case Stage::Missing: return "Missing";
	}
	return "";
}

std::string repository_line(const Row& r) {
	wslist::Entry e;
	e.roots = r.roots;
	return wslist::folders_line(e);
}

std::string sessions_line(const Row& r) {
	const int all = std::max(r.sessions, r.open);
	if (all == 0) return "\xE2\x80\x94"; // —
	if (r.open > 0) return std::format("{} \xC2\xB7 {} open", all, r.open);
	return std::to_string(all);
}

std::string changes_line(const Row& r) {
	if (r.changes == 0) return "\xE2\x80\x94";
	if (r.unreviewed > 0) return std::format("{} \xC2\xB7 {} new", r.changes, r.unreviewed);
	return std::to_string(r.changes);
}

namespace {

struct SortInfo {
	Sort sort;
	std::string_view key, label;
};
constexpr SortInfo kSorts[] = {
	{ Sort::Active, "active", "Last Active" },
	{ Sort::Size, "size", "Size" },
	{ Sort::Name, "name", "Name" },
	{ Sort::Sessions, "sessions", "Sessions" },
	{ Sort::Changes, "changes", "Changes" },
	{ Sort::Repository, "repo", "Repository" },
	{ Sort::State, "state", "State" },
};

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out)
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
	return out;
}

} // namespace

std::optional<Sort> sort_of(std::string_view key) {
	for (const SortInfo& s : kSorts)
		if (s.key == key) return s.sort;
	return std::nullopt;
}

std::string_view sort_key(Sort s) {
	for (const SortInfo& i : kSorts)
		if (i.sort == s) return i.key;
	return "active";
}

std::string_view sort_label(Sort s) {
	for (const SortInfo& i : kSorts)
		if (i.sort == s) return i.label;
	return "";
}

const std::vector<Sort>& sorts() {
	static const std::vector<Sort> all = [] {
		std::vector<Sort> v;
		for (const SortInfo& s : kSorts) v.push_back(s.sort);
		return v;
	}();
	return all;
}

void sort_rows(std::vector<Row>& rows, Sort by) {
	auto by_name = [](const Row& a, const Row& b) {
		const std::string la = lower(a.name), lb = lower(b.name);
		return la != lb ? la < lb : a.id < b.id;
	};
	std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
		switch (by) {
		case Sort::Active:
			if (a.used != b.used) return a.used > b.used;
			break;
		case Sort::Size:
			if (total(a) != total(b)) return total(a) > total(b);
			break;
		case Sort::Sessions:
			if (std::max(a.sessions, a.open) != std::max(b.sessions, b.open)) return std::max(a.sessions, a.open) > std::max(b.sessions, b.open);
			break;
		case Sort::Changes:
			if (a.unreviewed != b.unreviewed) return a.unreviewed > b.unreviewed;
			if (a.changes != b.changes) return a.changes > b.changes;
			break;
		case Sort::Repository: {
			const std::string ra = lower(repository_line(a)), rb = lower(repository_line(b));
			if (ra != rb) return ra < rb;
			break;
		}
		case Sort::State:
			if (stage_of(a) != stage_of(b)) return static_cast<int>(stage_of(a)) < static_cast<int>(stage_of(b));
			break;
		case Sort::Name: break;
		}
		return by_name(a, b);
	});
}

bool matches(const Row& r, std::string_view query) {
	std::string hay = r.name;
	for (const std::string& root : r.roots) hay += "  " + root;
	if (!r.branch.empty()) hay += "  " + r.branch;
	return fuzzy::score(query, hay).has_value();
}

std::string ago(int64_t then_ms, int64_t now_ms) {
	if (then_ms <= 0) return "Never";
	const int64_t s = std::max<int64_t>(0, (now_ms - then_ms) / 1000);
	if (s < 60) return "Just now";
	if (s < 3600) return std::format("{} min ago", s / 60);
	if (s < 86400) return std::format("{} h ago", s / 3600);
	const int64_t d = s / 86400;
	if (d == 1) return "Yesterday";
	if (d < 14) return std::format("{} days ago", d);
	if (d < 60) return std::format("{} weeks ago", d / 7);
	if (d < 730) return std::format("{} months ago", d / 30);
	return std::format("{} years ago", d / 365);
}

namespace {

// the worst aspect ratio of a row of areas laid along a side of length `side`
double worst(const std::vector<double>& row, double side) {
	if (row.empty() || side <= 0.0) return 1e300;
	const double sum = std::accumulate(row.begin(), row.end(), 0.0);
	const double mx = *std::max_element(row.begin(), row.end()), mn = *std::min_element(row.begin(), row.end());
	const double s2 = side * side, sum2 = sum * sum;
	if (mn <= 0.0 || sum2 <= 0.0) return 1e300;
	return std::max(s2 * mx / sum2, sum2 / (s2 * mn));
}

} // namespace

std::vector<Rect> squarify(const std::vector<double>& weights, float x, float y, float w, float h) {
	std::vector<Rect> out;
	if (w <= 0.0f || h <= 0.0f) return out;
	std::vector<size_t> order;
	double sum = 0.0;
	for (size_t i = 0; i < weights.size(); ++i)
		if (weights[i] > 0.0 && std::isfinite(weights[i])) {
			order.push_back(i);
			sum += weights[i];
		}
	if (order.empty()) return out;
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return weights[a] > weights[b]; });
	// the weights as areas of the rectangle
	const double scale = static_cast<double>(w) * static_cast<double>(h) / sum;
	double rx = x, ry = y, rw = w, rh = h;
	size_t at = 0;
	while (at < order.size()) {
		const double side = std::min(rw, rh);
		std::vector<double> row;
		size_t end = at;
		while (end < order.size()) {
			std::vector<double> next = row;
			next.push_back(weights[order[end]] * scale);
			if (!row.empty() && worst(next, side) > worst(row, side)) break;
			row = std::move(next);
			++end;
		}
		const double area = std::accumulate(row.begin(), row.end(), 0.0);
		const bool last = end >= order.size();
		if (rw >= rh) {
			// a column on the left, the row's rectangles stacked in it
			const double cw = last ? rw : area / rh;
			double cy = ry;
			for (size_t k = at; k < end; ++k) {
				const bool final_one = k + 1 == end;
				const double ch = final_one ? ry + rh - cy : row[k - at] / cw;
				out.push_back({ static_cast<float>(rx), static_cast<float>(cy), static_cast<float>(cw), static_cast<float>(ch), order[k] });
				cy += ch;
			}
			rx += cw;
			rw -= cw;
		} else {
			// a band on top, the row's rectangles side by side
			const double bh = last ? rh : area / rw;
			double cx = rx;
			for (size_t k = at; k < end; ++k) {
				const bool final_one = k + 1 == end;
				const double cw = final_one ? rx + rw - cx : row[k - at] / bh;
				out.push_back({ static_cast<float>(cx), static_cast<float>(ry), static_cast<float>(cw), static_cast<float>(bh), order[k] });
				cx += cw;
			}
			ry += bh;
			rh -= bh;
		}
		at = end;
		if (rw <= 0.0 || rh <= 0.0) break;
	}
	return out;
}

} // namespace ed::wsman
