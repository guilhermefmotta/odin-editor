#include "browser/resolver.hpp"

#include <algorithm>
#include <memory>
#include <mutex>
#include <regex>

namespace ed::browser {

namespace {

bool is_absolute(const std::string& p) {
	return p.starts_with("/") || (p.size() > 2 && p[1] == ':') || p.find("://") != std::string::npos;
}

std::string regex_escape(const std::string& s) {
	static const std::regex kSpecial(R"([.^$|()\[\]{}*+?\\/-])");
	return std::regex_replace(s, kSpecial, R"(\$&)");
}

std::string base_name(const std::string& path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

// the places a reported path may be at: itself (absolute), under each root, and its tails under
// each root (a path of a container / another checkout: "/app/src/x.ts" -> <root>/src/x.ts)
std::vector<std::string> places_for(const std::string& file, const std::vector<std::string>& roots) {
	std::vector<std::string> out;
	if (is_absolute(file)) out.push_back(file);
	std::vector<std::string> tails;
	std::string rest = file;
	while (!rest.empty() && rest.front() == '/') rest.erase(0, 1);
	for (int i = 0; i < 6 && !rest.empty(); ++i) {
		tails.push_back(rest);
		const size_t slash = rest.find('/');
		if (slash == std::string::npos) break;
		rest = rest.substr(slash + 1);
	}
	for (const std::string& tail : tails)
		for (const std::string& root : roots) out.push_back(join_relative(root, tail));
	std::vector<std::string> unique;
	for (std::string& p : out)
		if (std::find(unique.begin(), unique.end(), p) == unique.end()) unique.push_back(std::move(p));
	return unique;
}

struct State {
	PickedElement element;
	std::vector<SourceCandidate> pending; // what the page said, one at a time
	std::vector<SourceCandidate> found;   // resolved, or kept as is (not found)
	std::vector<std::string> roots;
	WorkspaceIo io;
	std::function<void(std::vector<SourceCandidate>)> done;
};
using StatePtr = std::shared_ptr<State>;

void next(StatePtr s);

// the first of `paths` that exists (its text), in order
void first_existing(StatePtr s, std::vector<std::string> paths, size_t index,
	std::function<void(std::string path, std::optional<std::string> text)> then) {
	if (index >= paths.size()) return then({}, std::nullopt);
	const std::string path = paths[index];
	s->io.read(path, [s, paths = std::move(paths), index, then = std::move(then), path](std::optional<std::string> text) mutable {
		if (text) return then(path, std::move(text));
		first_existing(s, std::move(paths), index + 1, std::move(then));
	});
}

// every root searched for `query`; the hits of all of them
void search_all(StatePtr s, std::string query, bool regex, std::string include, std::function<void(std::vector<WorkspaceHit>)> then) {
	if (s->roots.empty()) return then({});
	struct Gather {
		std::mutex mutex;
		size_t left = 0;
		std::vector<WorkspaceHit> hits;
	};
	auto g = std::make_shared<Gather>();
	g->left = s->roots.size();
	for (const std::string& root : s->roots) {
		s->io.search(root, query, regex, include, [g, then](std::vector<WorkspaceHit> hits) {
			bool last = false;
			{
				std::lock_guard lock(g->mutex);
				for (auto& h : hits) g->hits.push_back(std::move(h));
				last = --g->left == 0;
			}
			if (last) then(std::move(g->hits));
		});
	}
}

void add_found(State& s, SourceCandidate c) {
	for (const SourceCandidate& f : s.found)
		if (f.file == c.file && f.line == c.line) return;
	s.found.push_back(std::move(c));
}

// a reported file: found in the workspace (its line located when the framework gave none)
void resolve_file(StatePtr s, SourceCandidate c) {
	first_existing(s, places_for(c.file, s->roots), 0, [s, c](std::string path, std::optional<std::string> text) mutable {
		if (text) {
			c.file = path;
			c.resolved = true;
			if (c.line <= 0) {
				int from = 1;
				if (path.ends_with(".vue")) {
					const size_t t = text->find("<template");
					if (t != std::string::npos) from = 1 + static_cast<int>(std::count(text->begin(), text->begin() + static_cast<std::ptrdiff_t>(t), '\n'));
				}
				c.line = locate_in_template(*text, s->element, from);
			}
			add_found(*s, std::move(c));
			return next(s);
		}
		// not at any of those places: a file of that name in the workspace whose path ends the same way
		const std::string name = base_name(c.file);
		const std::string tag = s->element.chain.empty() ? std::string("<") : "<" + s->element.chain.front().tag;
		search_all(s, tag, false, name, [s, c](std::vector<WorkspaceHit> hits) mutable {
			std::string best;
			std::string tail = c.file;
			while (!tail.empty() && tail.front() == '/') tail.erase(0, 1);
			for (const WorkspaceHit& h : hits) {
				if (base_name(h.path) != base_name(c.file)) continue;
				if (best.empty() || (h.path.ends_with(tail) && !best.ends_with(tail)) || (h.path.ends_with(tail) == best.ends_with(tail) && h.path.size() < best.size())) best = h.path;
			}
			if (best.empty()) {
				add_found(*s, std::move(c)); // kept as the page said it (not found)
				return next(s);
			}
			c.file = best;
			c.resolved = true;
			c.confidence = std::max(0.3, c.confidence - 0.1);
			s->io.read(best, [s, c](std::optional<std::string> text) mutable {
				if (text && c.line <= 0) c.line = locate_in_template(*text, s->element);
				add_found(*s, std::move(c));
				next(s);
			});
		});
	});
}

// an Angular component: its .ts by selector (else class name), then its template and styles
void resolve_angular(StatePtr s, SourceCandidate c) {
	std::string query;
	if (!c.selector.empty()) query = R"(selector\s*:\s*['"`])" + regex_escape(c.selector) + R"(['"`])";
	else if (!c.component.empty()) query = R"(class\s+)" + regex_escape(c.component) + R"(\b)";
	else return next(s);
	search_all(s, query, true, "*.ts", [s, c](std::vector<WorkspaceHit> hits) mutable {
		std::erase_if(hits, [](const WorkspaceHit& h) { return h.path.ends_with(".spec.ts") || h.path.ends_with(".d.ts"); });
		if (hits.empty()) {
			add_found(*s, std::move(c));
			return next(s);
		}
		const WorkspaceHit ts = hits.front();
		s->io.read(ts.path, [s, c, ts](std::optional<std::string> source) mutable {
			if (!source) {
				add_found(*s, std::move(c));
				return next(s);
			}
			// the component's name, when the page only knew its host's tag
			if (c.component.empty()) {
				static const std::regex kClass(R"(export\s+class\s+(\w+))");
				std::smatch m;
				if (std::regex_search(*source, m, kClass)) c.component = m[1].str();
			}
			const std::string label = c.component.empty() ? "<" + c.selector + ">" : c.component;
			SourceCandidate component = c;
			component.file = ts.path;
			component.line = ts.line;
			component.resolved = true;
			component.confidence = 0.6;
			component.why = "Angular component " + label + " (class)";
			std::vector<SourceCandidate> styles;
			for (const std::string& url : style_urls_of(*source)) {
				SourceCandidate st = c;
				st.file = join_relative(parent_dir(ts.path), url);
				st.line = 1;
				st.resolved = true;
				st.confidence = 0.45;
				st.why = "Angular component " + label + " (styles)";
				styles.push_back(std::move(st));
			}
			const std::string template_url = template_url_of(*source);
			auto finish = [s, component, styles](std::optional<SourceCandidate> tmpl) mutable {
				if (tmpl) add_found(*s, std::move(*tmpl));
				add_found(*s, std::move(component));
				for (SourceCandidate& st : styles) add_found(*s, std::move(st));
				next(s);
			};
			if (template_url.empty()) {
				const int inline_line = inline_template_line(*source);
				if (inline_line > 0) {
					SourceCandidate t = c;
					t.file = ts.path;
					t.line = locate_in_template(*source, s->element, inline_line);
					if (t.line <= 0) t.line = inline_line;
					t.resolved = true;
					t.confidence = 0.85;
					t.why = "Angular component " + label + " (inline template)";
					return finish(std::move(t));
				}
				return finish(std::nullopt);
			}
			const std::string template_path = join_relative(parent_dir(ts.path), template_url);
			s->io.read(template_path, [s, c, label, template_path, finish](std::optional<std::string> text) mutable {
				if (!text) return finish(std::nullopt);
				SourceCandidate t = c;
				t.file = template_path;
				t.line = locate_in_template(*text, s->element);
				t.resolved = true;
				t.confidence = t.line > 0 ? 0.9 : 0.75;
				t.why = "Angular component " + label + " (template)";
				if (t.line <= 0) t.line = 1;
				finish(std::move(t));
			});
		});
	});
}

// nothing the frameworks said was found: the element's text, else its classes, in the templates
void fallback(StatePtr s) {
	const NodeStep* e = s->element.chain.empty() ? nullptr : &s->element.chain.front();
	std::string snippet = s->element.text.substr(0, std::min<size_t>(s->element.text.size(), 60));
	if (const size_t cut = snippet.find_first_of(".!?\n"); cut != std::string::npos && cut >= 3) snippet.resize(cut);
	while (!snippet.empty() && snippet.back() == ' ') snippet.pop_back();
	auto finish = [s] {
		std::stable_sort(s->found.begin(), s->found.end(), [](const SourceCandidate& a, const SourceCandidate& b) {
			if (a.resolved != b.resolved) return a.resolved;
			return a.confidence > b.confidence;
		});
		if (s->done) s->done(std::move(s->found));
	};
	auto by_class = [s, e, finish] {
		std::string cls;
		if (e)
			for (const std::string& c : e->classes)
				if (!generated_class(c)) {
					cls = c;
					break;
				}
		if (cls.empty()) return finish();
		search_all(s, "class=\"[^\"]*\\b" + regex_escape(cls) + "\\b", true, kTemplateGlobs, [s, cls, finish](std::vector<WorkspaceHit> hits) {
			int n = 0;
			for (const WorkspaceHit& h : hits) {
				if (++n > 5) break;
				SourceCandidate c;
				c.framework = "class";
				c.file = h.path;
				c.line = h.line;
				c.resolved = true;
				c.confidence = hits.size() == 1 ? 0.4 : 0.25;
				c.why = "class \"" + cls + "\" found in the workspace";
				add_found(*s, std::move(c));
			}
			finish();
		});
	};
	if (snippet.size() < 3) return by_class();
	search_all(s, snippet, false, kTemplateGlobs, [s, snippet, by_class, finish](std::vector<WorkspaceHit> hits) {
		std::erase_if(hits, [](const WorkspaceHit& h) { return h.path.ends_with(".spec.ts") || h.path.ends_with(".test.ts") || h.path.ends_with(".test.tsx"); });
		if (hits.empty()) return by_class();
		int n = 0;
		for (const WorkspaceHit& h : hits) {
			if (++n > 5) break;
			SourceCandidate c;
			c.framework = "text";
			c.file = h.path;
			c.line = h.line;
			c.resolved = true;
			c.confidence = hits.size() == 1 ? 0.6 : 0.4;
			c.why = "text \"" + snippet + "\" found in the workspace";
			add_found(*s, std::move(c));
		}
		finish();
	});
}

void next(StatePtr s) {
	if (s->pending.empty()) {
		const bool any = std::any_of(s->found.begin(), s->found.end(), [](const SourceCandidate& c) { return c.resolved; });
		if (!any) return fallback(s);
		std::stable_sort(s->found.begin(), s->found.end(), [](const SourceCandidate& a, const SourceCandidate& b) {
			if (a.resolved != b.resolved) return a.resolved;
			return a.confidence > b.confidence;
		});
		if (s->done) s->done(std::move(s->found));
		return;
	}
	SourceCandidate c = std::move(s->pending.front());
	s->pending.erase(s->pending.begin());
	if (!c.file.empty()) return resolve_file(s, std::move(c));
	if (c.framework == "angular") return resolve_angular(s, std::move(c));
	add_found(*s, std::move(c));
	next(s);
}

} // namespace

std::string parent_dir(const std::string& path) {
	const size_t slash = path.find_last_of('/');
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string join_relative(const std::string& dir, const std::string& relative) {
	if (relative.empty()) return dir;
	if (is_absolute(relative) && !relative.starts_with("/")) return relative;
	// the scheme part of a URI (ssh://host) is kept whole
	std::string prefix;
	std::string rest = dir;
	if (const size_t scheme = dir.find("://"); scheme != std::string::npos) {
		const size_t slash = dir.find('/', scheme + 3);
		prefix = dir.substr(0, slash == std::string::npos ? dir.size() : slash);
		rest = slash == std::string::npos ? std::string() : dir.substr(slash);
	}
	std::vector<std::string> parts;
	bool absolute = rest.starts_with("/");
	std::string drive;
	auto push = [&parts](const std::string& p) {
		size_t start = 0;
		while (start <= p.size()) {
			size_t slash = p.find_first_of("/\\", start);
			if (slash == std::string::npos) slash = p.size();
			const std::string piece = p.substr(start, slash - start);
			if (piece == "..") {
				if (!parts.empty()) parts.pop_back();
			} else if (!piece.empty() && piece != ".") parts.push_back(piece);
			if (slash == p.size()) break;
			start = slash + 1;
		}
	};
	if (rest.size() > 2 && rest[1] == ':') { // C:/x
		drive = rest.substr(0, 2);
		rest = rest.substr(2);
		absolute = true;
	}
	push(rest);
	if (relative.starts_with("/")) parts.clear();
	push(relative);
	std::string out = prefix + drive;
	if (!absolute && parts.empty()) return out.empty() ? "." : out;
	for (size_t i = 0; i < parts.size(); ++i) out += (i == 0 && !absolute && prefix.empty() && drive.empty() ? "" : "/") + parts[i];
	return out;
}

void resolve_sources(const PickedElement& element, std::vector<SourceCandidate> candidates, std::vector<std::string> roots, WorkspaceIo io,
	std::function<void(std::vector<SourceCandidate>)> done) {
	auto s = std::make_shared<State>();
	s->element = element;
	s->pending = std::move(candidates);
	s->roots = std::move(roots);
	s->io = std::move(io);
	s->done = std::move(done);
	next(s);
}

} // namespace ed::browser
