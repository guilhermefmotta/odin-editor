// The corpus half of graphify's extraction (graphify/extract.py's extract() post-passes,
// extractors/resolution.py, symbol_resolution.py): every file's facts (extract.cpp) merged into one
// graph. In graphify's order:
//   1. ids two files both minted are re-keyed per file (make_id(source_file, id): graphify's
//      _disambiguate_colliding_node_ids), so shape.cpp and shape.hpp keep distinct nodes;
//   2. imports resolve to files (Python modules and packages, JS/TS relative paths with their
//      extensions and index files, C/C++ includes, Go packages through go.mod, Rust crate paths,
//      Java / Kotlin / C# / PHP packages and namespaces, Bash `source`), binding the names they bring;
//   3. out-of-class definitions (C++ `Square::area`, a Rust impl of a type elsewhere) join their class;
//   4. bases and type references resolve to classes (in the file, imported, same package, included,
//      unique in the corpus); an unknown base becomes a source-less stub node, as graphify's;
//   5. calls resolve: through imports (EXTRACTED), static calls on a known class (EXTRACTED), a
//      variable whose type is known or an inherited method (INFERRED 0.85), the same Go package or
//      a C function another file defines (INFERRED 0.85);
//   6. Python `uses` (a name a definition imports and reads: INFERRED 0.95), interface
//      `dispatches_to` (C#, Java, Kotlin: INFERRED 0.85);
//   7. Odin: `tests` edges (INFERRED) from test functions / test files to what they test.
#include "graph/extract.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <chrono>
#include <unordered_set>
#include <atomic>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

namespace ed::graph {
namespace {

namespace fs = std::filesystem;

int family(Lang l) {
	switch (l) {
	case Lang::JavaScript:
	case Lang::TypeScript:
	case Lang::Tsx: return 1;
	case Lang::C:
	case Lang::Cpp: return 2;
	case Lang::Java:
	case Lang::Kotlin: return 3;
	default: return 10 + static_cast<int>(l);
	}
}

std::string dir_of(const std::string& rel) {
	size_t slash = rel.rfind('/');
	return slash == std::string::npos ? std::string() : rel.substr(0, slash);
}
std::string base_of(const std::string& rel) {
	size_t slash = rel.rfind('/');
	return slash == std::string::npos ? rel : rel.substr(slash + 1);
}

// "a/./b/../c" -> "a/c"; false when it climbs above the root
bool normalize_path(const std::string& path, std::string& out) {
	std::vector<std::string> parts;
	size_t i = 0;
	while (i <= path.size()) {
		size_t j = path.find('/', i);
		if (j == std::string::npos) j = path.size();
		std::string seg = path.substr(i, j - i);
		if (seg == "..") {
			if (parts.empty()) return false;
			parts.pop_back();
		} else if (!seg.empty() && seg != ".") parts.push_back(seg);
		i = j + 1;
	}
	out.clear();
	for (auto& p : parts) out += (out.empty() ? "" : "/") + p;
	return true;
}
std::string join(const std::string& dir, const std::string& rel) { return dir.empty() ? rel : dir + "/" + rel; }

std::string last_seg(std::string_view s) {
	size_t best = std::string_view::npos;
	for (std::string_view sep : { "::", ".", "\\", "/" }) {
		size_t p = s.rfind(sep);
		if (p != std::string_view::npos && (best == std::string_view::npos || p + sep.size() > best)) best = p + sep.size();
	}
	return std::string(best == std::string_view::npos ? s : s.substr(best));
}
std::string qualifier(std::string_view s, std::string_view sep) {
	size_t p = s.rfind(sep);
	return p == std::string_view::npos ? std::string() : std::string(s.substr(0, p));
}

std::string plain_name(const std::string& label) {
	std::string s = label;
	if (!s.empty() && s[0] == '.') s.erase(0, 1);
	if (s.size() > 2 && s.compare(s.size() - 2, 2, "()") == 0) s.resize(s.size() - 2);
	size_t colons = s.rfind("::");
	if (colons != std::string::npos) s = s.substr(colons + 2);
	std::string out;
	for (char c : s)
		if (c != '_') out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

struct Binding {
	std::vector<int> files;  // a module / package / namespace bound to a name
	std::string symbol;      // a class or function bound to a name
};

struct CorpusIndex {
	std::vector<FileFacts>& files;
	fs::path root;
	std::unordered_map<std::string, int> by_rel;
	std::unordered_map<std::string, int> py_modules;               // dotted -> file
	std::unordered_map<std::string, std::vector<int>> by_dir;      // Go package dirs
	std::unordered_map<std::string, std::vector<int>> by_package;  // Java/Kotlin/C#/PHP package -> files
	std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> classes_by_name;
	std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> functions_by_name;
	std::unordered_map<std::string, std::unordered_map<std::string, std::string>> members; // class id -> name -> id
	std::unordered_map<std::string, std::string> kind_of;          // class id -> kind
	std::unordered_map<std::string, int> file_of;                  // node id -> file index
	std::unordered_map<std::string, std::vector<std::string>> bases; // class id -> resolved bases
	std::vector<std::unordered_map<std::string, Binding>> bindings;
	// class fields / instance attributes of every file (class id -> name -> type): a subclass in
	// another file reads them through its bases
	std::unordered_map<std::string, std::unordered_map<std::string, const VarType*>> class_vars;
	std::vector<std::vector<int>> visible;                          // C/C++ includes, Bash sources (transitive)
	std::vector<std::vector<Edge>> out_edges;
	std::map<std::string, Node> stubs;
	std::unordered_set<std::string> real_ids;
	std::unordered_set<std::string> edge_keys; // source \x1f target \x1f relation
	std::string go_module;

	explicit CorpusIndex(std::vector<FileFacts>& f, fs::path r) : files(f), root(std::move(r)) {}

	void edge(int fi, const std::string& s, const std::string& t, const char* relation, int line, const char* context = "",
		const char* confidence = conf::Extracted, double score = 1.0, double weight = 1.0) {
		if (s.empty() || t.empty() || (s == t && (files[fi].lang != Lang::Python || std::string_view(relation) != "calls"))) return; // graphify keeps Python recursion
		if (!edge_keys.insert(s + '\x1f' + t + '\x1f' + relation).second) return;
		Edge e;
		e.source = s;
		e.target = t;
		e.relation = relation;
		e.confidence = confidence;
		e.confidence_score = score;
		e.source_file = files[fi].rel;
		e.source_location = loc(line);
		e.weight = weight;
		e.context = context;
		out_edges[fi].push_back(std::move(e));
	}

	std::string stub(const std::string& id, const std::string& label, Lang lang) {
		if (id.empty()) return {};
		if (real_ids.count(id)) return id;
		if (!stubs.count(id)) {
			Node n;
			n.id = id;
			n.label = label;
			n.kind = "class";
			n.language = lang_name(lang);
			stubs.emplace(id, std::move(n));
		}
		return id;
	}

	// ---- 1. colliding ids ----

	// graphify's _merge_decl_def_classes: a symbol declared in Foo.h and defined in the sibling
	// Foo.cpp (`void Foo::bar() {}` ids like the in-class `bar`) is ONE node, the header's; the
	// definition file keeps its `contains` edge, the header keeps the `method`/`defines` one
	std::map<std::pair<int, std::string>, std::string> forced; // (file, id) -> the id its definition folds onto

	// quoted includes that name a file relative to the including one (graphify's exact include proof),
	// followed transitively
	std::unordered_map<std::string, int> rel_index;
	bool includes_exactly(int from, int to) {
		if (rel_index.empty())
			for (int i = 0; i < static_cast<int>(files.size()); ++i) rel_index.emplace(files[i].rel, i);
		std::vector<int> queue{ from };
		std::unordered_set<int> seen{ from };
		for (size_t q = 0; q < queue.size(); ++q) {
			int cur = queue[q];
			if (cur == to) return true;
			for (auto& imp : files[cur].imports) {
				if (imp.system) continue;
				std::string joined;
				if (!normalize_path(join(dir_of(files[cur].rel), imp.module), joined)) continue;
				auto it = rel_index.find(joined);
				if (it != rel_index.end() && seen.insert(it->second).second) queue.push_back(it->second);
			}
		}
		return false;
	}

	void merge_decl_def(std::unordered_map<std::string, std::vector<int>>& owners) {
		auto header = [](const std::string& rel) {
			for (const char* x : { ".h", ".hpp", ".hh", ".hxx" })
				if (rel.ends_with(x)) return true;
			return false;
		};
		auto impl = [](const std::string& rel) {
			for (const char* x : { ".c", ".cpp", ".cc", ".cxx", ".c++", ".m", ".mm", ".cu" })
				if (rel.ends_with(x)) return true;
			return false;
		};
		auto family = [](const FileFacts& f) { return dir_of(f.rel) + "/" + f.stem; };
		std::unordered_map<int, std::unordered_set<std::string>> drop; // file -> ids it hands to its header
		for (auto& [id, list] : owners) {
			if (list.size() < 2) continue;
			int head = -1, heads = 0;
			bool ok = true;
			for (int fi : list) {
				const FileFacts& f = files[fi];
				if ((f.lang != Lang::C && f.lang != Lang::Cpp) || family(f) != family(files[list[0]]) ||
					!(header(f.rel) || impl(f.rel)) || f.file_id == id) {
					ok = false;
					break;
				}
				if (header(f.rel)) head = fi, ++heads;
			}
			if (!ok || heads != 1) continue;
			// a class spelled out in two files (a forward declaration, a redefinition) stays apart
			int classes = 0;
			for (int fi : list)
				for (auto& n : files[fi].local.nodes)
					if (n.id == id && (n.kind == "class" || n.kind == "struct")) ++classes;
			if (classes > 1) continue;
			// zero-argument members: graphify folds those later (_merge_cpp_member_declarations), onto the
			// header's path-salted id, and only when declaration and definition carry the same signature
			bool zero = false;
			for (int fi : list) zero = zero || files[fi].zero_args.count(id);
			if (zero) {
				if (list.size() != 2) continue;
				int other = list[0] == head ? list[1] : list[0];
				auto a = files[head].zero_args.find(id), b = files[other].zero_args.find(id);
				if (a == files[head].zero_args.end() || b == files[other].zero_args.end() || a->second.empty() || a->second != b->second)
					continue;
				if (!includes_exactly(other, head)) continue; // graphify's _cpp_include_path proof
				forced[{ other, id }] = make_id({ files[head].rel, id });
				drop[other].insert(id);
				continue; // both files keep the id: the header's node is salted as usual
			}
			for (int fi : list)
				if (fi != head) drop[fi].insert(id);
			list = { head };
		}
		for (auto& [fi, ids] : drop) {
			FileFacts& f = files[fi];
			std::erase_if(f.local.nodes, [&](const Node& n) { return ids.count(n.id) > 0; });
			std::erase_if(f.local.edges, [&](const Edge& e) {
				return ids.count(e.target) && (e.relation == rel::Method || e.relation == "defines");
			});
		}
	}

	void disambiguate() {
		std::unordered_map<std::string, std::vector<int>> owners;
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			std::unordered_set<std::string> mine;
			for (auto& n : files[i].local.nodes)
				if (mine.insert(n.id).second) owners[n.id].push_back(i);
		}
		merge_decl_def(owners);
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			FileFacts& f = files[i];
			std::unordered_map<std::string, std::string> rename;
			for (auto& n : f.local.nodes) {
				auto it = owners.find(n.id);
				if (it != owners.end() && it->second.size() > 1) rename.emplace(n.id, make_id({ f.rel, n.id }));
			}
			for (auto it = forced.lower_bound({ i, std::string() }); it != forced.end() && it->first.first == i; ++it)
				rename[it->first.second] = it->second;
			if (rename.empty()) continue;
			auto re = [&](std::string& id) {
				auto it = rename.find(id);
				if (it != rename.end()) id = it->second;
			};
			for (auto& n : f.local.nodes) re(n.id);
			for (auto& e : f.local.edges) re(e.source), re(e.target);
			re(f.file_id);
			for (auto& c : f.calls) re(c.caller), re(c.caller_class);
			for (auto& r : f.refs) re(r.source);
			for (auto& v : f.vars) re(v.scope);
			for (auto& [k, v] : f.top_functions) re(v);
			for (auto& [k, v] : f.top_classes) re(v);
			std::unordered_map<std::string, std::unordered_map<std::string, std::string>> members;
			for (auto& [cls, m] : f.members) {
				std::string c = cls;
				// a Go method's owner lives in another file of the package: renamed only if ours
				re(c);
				for (auto& [k, v] : m) re(v);
				members[c] = m;
			}
			f.members = std::move(members);
			std::unordered_map<std::string, std::string> kinds;
			for (auto& [k, v] : f.class_kind) {
				std::string c = k;
				re(c);
				kinds[c] = v;
			}
			f.class_kind = std::move(kinds);
			for (auto& u : f.name_uses) re(u.first);
			{
				std::unordered_map<std::string, std::string> q;
				for (auto& [k, v] : f.cpp_qualified) {
					std::string c = k;
					re(c);
					q[c] = v;
				}
				f.cpp_qualified = std::move(q);
				std::unordered_set<std::string> fw;
				for (auto& k : f.cpp_forward) {
					std::string c = k;
					re(c);
					fw.insert(c);
				}
				f.cpp_forward = std::move(fw);
			}
			for (auto& m : f.out_of_class_methods) re(std::get<1>(m));
		}
	}

	// ---- indexes ----

	void index() {
		bindings.resize(files.size());
		visible.resize(files.size());
		out_edges.resize(files.size());
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			FileFacts& f = files[i];
			by_rel.emplace(f.rel, i);
			for (auto& n : f.local.nodes) {
				real_ids.insert(n.id);
				file_of.emplace(n.id, i);
			}
			for (auto& [name, id] : f.top_classes) classes_by_name[name].emplace_back(i, id);
			for (auto& [name, id] : f.top_functions) functions_by_name[name].emplace_back(i, id);
			for (auto& [cls, m] : f.members) {
				auto& dst = members[cls];
				for (auto& [k, v] : m) dst.emplace(k, v);
				// nested classes are members too: reachable as classes by name
				for (auto& [k, v] : m)
					if (f.class_kind.count(v)) classes_by_name[k].emplace_back(i, v);
			}
			for (auto& [k, v] : f.class_kind) kind_of.emplace(k, v);
			for (auto& v : f.vars)
				if (f.class_kind.count(v.scope)) class_vars[v.scope].emplace(v.var, &v);
			if (f.lang == Lang::Python) {
				std::string dotted = f.stem;
				std::replace(dotted.begin(), dotted.end(), '/', '.');
				if (base_of(f.stem) == "__init__") dotted = dotted.size() > 9 ? dotted.substr(0, dotted.size() - 9) : std::string();
				py_modules.emplace(dotted, i);
			}
			if (f.lang == Lang::Go) by_dir[dir_of(f.rel)].push_back(i);
			if (!f.package.empty() && f.lang != Lang::Go) by_package[f.package].push_back(i);
		}
		for (auto& [name, list] : classes_by_name) std::sort(list.begin(), list.end());
		for (auto& [name, list] : functions_by_name) std::sort(list.begin(), list.end());
		std::ifstream gomod(root / "go.mod");
		std::string line;
		while (std::getline(gomod, line)) {
			if (line.rfind("module ", 0) == 0) {
				go_module = line.substr(7);
				while (!go_module.empty() && (go_module.back() == '\r' || go_module.back() == ' ')) go_module.pop_back();
				break;
			}
		}
	}

	int find_rel(const std::string& rel) const {
		auto it = by_rel.find(rel);
		return it == by_rel.end() ? -1 : it->second;
	}

	// ---- 2. imports ----

	int py_resolve(const FileFacts& f, const std::string& module) {
		size_t level = 0;
		while (level < module.size() && module[level] == '.') ++level;
		std::string rest = module.substr(level);
		std::string path = rest;
		std::replace(path.begin(), path.end(), '.', '/');
		if (level > 0) {
			std::string base = dir_of(f.rel);
			for (size_t k = 1; k < level; ++k) base = dir_of(base);
			std::string cand = path.empty() ? base : join(base, path);
			int hit = find_rel(cand + ".py");
			if (hit < 0) hit = find_rel(join(cand, "__init__.py"));
			if (hit < 0) hit = find_rel(cand + ".pyi");
			return hit;
		}
		auto it = py_modules.find(rest);
		if (it != py_modules.end()) return it->second;
		// src layouts and nested roots: a unique module whose dotted name ends with this one
		int found = -1;
		for (auto& [dotted, idx] : py_modules) {
			if (dotted.size() > rest.size() && dotted.compare(dotted.size() - rest.size(), rest.size(), rest) == 0 &&
				dotted[dotted.size() - rest.size() - 1] == '.') {
				if (found >= 0 && found != idx) return -1;
				found = idx;
			}
		}
		if (found < 0) {
			// relative to the file's own folder (implicit relative, scripts)
			std::string cand = join(dir_of(f.rel), path);
			found = find_rel(cand + ".py");
			if (found < 0) found = find_rel(join(cand, "__init__.py"));
		}
		return found;
	}

	// a name a file exports: its own definition, or one it imported (re-export, depth-limited)
	std::string exported(int fi, const std::string& name, int depth = 0) {
		const FileFacts& f = files[fi];
		auto c = f.top_classes.find(name);
		if (c != f.top_classes.end()) return c->second;
		auto fn = f.top_functions.find(name);
		if (fn != f.top_functions.end()) return fn->second;
		if (depth > 4) return {};
		auto b = bindings[fi].find(name);
		if (b != bindings[fi].end() && !b->second.symbol.empty()) return b->second.symbol;
		return {};
	}

	int js_resolve(const FileFacts& f, const std::string& spec) {
		if (spec.empty() || (spec[0] != '.' && spec[0] != '/')) {
			// "@/x" and "~/x": the usual src alias
			if (spec.size() > 2 && (spec[0] == '@' || spec[0] == '~') && spec[1] == '/') {
				for (std::string base : { std::string("src/") + spec.substr(2), spec.substr(2) }) {
					int hit = js_try(base);
					if (hit >= 0) return hit;
				}
			}
			return -1;
		}
		std::string joined;
		if (!normalize_path(spec[0] == '/' ? spec.substr(1) : join(dir_of(f.rel), spec), joined)) return -1;
		return js_try(joined);
	}
	int js_try(const std::string& p) {
		static const char* exts[] = { "", ".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs", ".mts", ".cts", ".d.ts" };
		for (auto* e : exts) {
			int hit = find_rel(p + e);
			if (hit >= 0 && (files[hit].lang == Lang::JavaScript || files[hit].lang == Lang::TypeScript || files[hit].lang == Lang::Tsx))
				return hit;
		}
		for (const char* from : { ".js", ".jsx", ".mjs" }) {
			size_t n = std::strlen(from);
			if (p.size() > n && p.compare(p.size() - n, n, from) == 0) {
				std::string stem = p.substr(0, p.size() - n);
				for (auto* e : { ".ts", ".tsx", ".mts" }) {
					int hit = find_rel(stem + e);
					if (hit >= 0) return hit;
				}
			}
		}
		for (auto* e : exts) {
			if (!*e) continue;
			int hit = find_rel(p + "/index" + e);
			if (hit >= 0) return hit;
		}
		return -1;
	}

	int c_resolve(const FileFacts& f, const std::string& path) {
		std::string joined;
		if (normalize_path(join(dir_of(f.rel), path), joined)) {
			int hit = find_rel(joined);
			if (hit >= 0) return hit;
		}
		if (normalize_path(path, joined)) {
			int hit = find_rel(joined);
			if (hit >= 0) return hit;
		}
		// a unique file whose path ends with the include ("include/foo/bar.h" for "foo/bar.h")
		int found = -1;
		std::string suffix = "/" + path;
		for (auto& [rel, idx] : by_rel) {
			if (rel.size() > suffix.size() && rel.compare(rel.size() - suffix.size(), suffix.size(), suffix) == 0) {
				if (found >= 0) {
					// prefer the one closest to the including file
					std::string d = dir_of(f.rel);
					bool a = files[found].rel.rfind(d, 0) == 0, b = rel.rfind(d, 0) == 0;
					if (a == b) return -1;
					if (b) found = idx;
					continue;
				}
				found = idx;
			}
		}
		return found;
	}

	std::vector<int> go_resolve(const std::string& path) {
		std::string dir;
		if (!go_module.empty() && (path == go_module || path.rfind(go_module + "/", 0) == 0)) {
			dir = path.size() == go_module.size() ? std::string() : path.substr(go_module.size() + 1);
			auto it = by_dir.find(dir);
			if (it != by_dir.end()) return it->second;
		}
		// nested modules: the longest package folder the import path ends with
		std::string best;
		bool found = false;
		for (auto& [d, list] : by_dir) {
			if (d.empty()) continue;
			if (path.size() > d.size() && path.compare(path.size() - d.size(), d.size(), d) == 0 && path[path.size() - d.size() - 1] == '/') {
				if (!found || d.size() > best.size()) best = d, found = true;
			}
		}
		if (found && path.find('.') != std::string::npos) return by_dir[best];
		return {};
	}

	// a Rust path ("crate::a::B", "super::x") -> (module file, remaining symbol)
	std::pair<int, std::string> rust_resolve(const FileFacts& f, const std::string& path) {
		std::vector<std::string> segs;
		size_t i = 0;
		while (i <= path.size()) {
			size_t j = path.find("::", i);
			if (j == std::string::npos) j = path.size();
			segs.push_back(path.substr(i, j - i));
			i = j + 2;
		}
		if (segs.empty()) return { -1, {} };
		// the crate root: the nearest folder above the file with lib.rs or main.rs
		std::string d = dir_of(f.rel);
		std::string crate_dir;
		for (std::string cur = d;; cur = dir_of(cur)) {
			if (find_rel(join(cur, "lib.rs")) >= 0 || find_rel(join(cur, "main.rs")) >= 0) { crate_dir = cur; break; }
			if (cur.empty()) { crate_dir = d; break; }
		}
		auto module_file = [&](const std::string& dir) -> int {
			int hit = find_rel(join(dir, "lib.rs"));
			if (hit < 0) hit = find_rel(join(dir, "main.rs"));
			if (hit < 0) hit = find_rel(join(dir, "mod.rs"));
			if (hit < 0 && !dir.empty()) hit = find_rel(dir + ".rs");
			return hit;
		};
		std::string base = f.stem;
		std::string self_dir = (base_of(base) == "mod" || base_of(base) == "lib" || base_of(base) == "main") ? dir_of(f.rel) : f.stem;
		std::string cur;
		size_t k = 0;
		if (segs[0] == "crate") cur = crate_dir, k = 1;
		else if (segs[0] == "self") cur = self_dir, k = 1;
		else if (segs[0] == "super") {
			cur = dir_of(self_dir);
			k = 1;
			while (k < segs.size() && segs[k] == "super") cur = dir_of(cur), ++k;
		} else return { -1, {} };
		int file = cur == crate_dir ? module_file(cur) : (find_rel(cur + ".rs") >= 0 ? find_rel(cur + ".rs") : module_file(cur));
		for (; k + 1 < segs.size(); ++k) {
			std::string next = join(cur, segs[k]);
			int hit = find_rel(next + ".rs");
			if (hit < 0) hit = find_rel(join(next, "mod.rs"));
			if (hit < 0) return { file, segs[k] };
			cur = next;
			file = hit;
		}
		if (k < segs.size()) {
			std::string next = join(cur, segs[k]);
			int hit = find_rel(next + ".rs");
			if (hit < 0) hit = find_rel(join(next, "mod.rs"));
			if (hit >= 0 && exported(file < 0 ? hit : file, segs[k]).empty()) return { hit, {} };
			return { file, segs[k] };
		}
		return { file, {} };
	}

	void resolve_imports(int fi) {
		FileFacts& f = files[fi];
		auto& bind = bindings[fi];
		auto bind_files = [&](const std::string& name, std::vector<int> list) {
			if (name.empty() || list.empty()) return;
			bind[name].files = std::move(list);
		};
		auto bind_symbol = [&](const std::string& name, const std::string& id) {
			if (name.empty() || id.empty()) return;
			bind[name].symbol = id;
		};
		bool is_init = base_of(f.rel) == "__init__.py";
		for (auto& imp : f.imports) {
			switch (f.lang) {
			case Lang::Python: {
				int target = py_resolve(f, imp.module);
				bool from = !imp.names.empty() || imp.wildcard;
				if (!from) {
					if (target >= 0) {
						edge(fi, f.file_id, files[target].file_id, rel::Imports, imp.line, "import");
						bind_files(imp.alias.empty() ? imp.module : imp.alias, { target });
						if (imp.alias.empty()) {
							// `import pkg.models` binds `pkg` too
							size_t dot = imp.module.find('.');
							if (dot != std::string::npos) {
								int top = py_resolve(f, imp.module.substr(0, dot));
								if (top >= 0) bind_files(imp.module.substr(0, dot), { top });
							}
						}
					} else edge(fi, f.file_id, make_id({ imp.module }), rel::Imports, imp.line, "import");
					break;
				}
				if (target < 0) {
					edge(fi, f.file_id, make_id({ imp.module }), rel::ImportsFrom, imp.line, "import");
					break;
				}
				edge(fi, f.file_id, files[target].file_id, rel::ImportsFrom, imp.line, "import");
				if (is_init && !imp.module.empty() && imp.module[0] == '.')
					edge(fi, f.file_id, files[target].file_id, "re_exports", imp.line, "export");
				std::string target_path = files[target].stem;
				if (base_of(target_path) == "__init__") target_path = dir_of(target_path);
				for (auto& [name, local] : imp.names) {
					std::string sym = exported(target, name);
					if (!sym.empty()) {
						edge(fi, f.file_id, sym, rel::Imports, imp.line, "import");
						bind_symbol(local, sym);
						continue;
					}
					int sub = find_rel(join(target_path, name) + ".py");
					if (sub < 0) sub = find_rel(join(join(target_path, name), "__init__.py"));
					if (sub >= 0) {
						edge(fi, f.file_id, files[sub].file_id, rel::ImportsFrom, imp.line, "import");
						bind_files(local, { sub });
					}
				}
				if (imp.wildcard) {
					for (auto& [n, id] : files[target].top_classes) bind_symbol(n, id);
					for (auto& [n, id] : files[target].top_functions) bind_symbol(n, id);
				}
				break;
			}
			case Lang::JavaScript:
			case Lang::TypeScript:
			case Lang::Tsx: {
				int target = js_resolve(f, imp.module);
				if (target < 0) {
					edge(fi, f.file_id, make_id({ "ref", imp.module }), rel::ImportsFrom, imp.line, "import");
					break;
				}
				edge(fi, f.file_id, files[target].file_id, rel::ImportsFrom, imp.line, imp.reexport ? "export" : "import");
				if (!imp.alias.empty()) bind_files(imp.alias, { target });
				for (auto& [name, local] : imp.names) {
					std::string sym = name == "default" ? exported(target, local) : exported(target, name);
					if (sym.empty() && name == "default") {
						// `export default X`: the file's only top-level class or function
						const FileFacts& t = files[target];
						if (t.top_classes.size() + t.top_functions.size() == 1)
							sym = t.top_classes.empty() ? t.top_functions.begin()->second : t.top_classes.begin()->second;
					}
					if (sym.empty()) {
						if (name == "default") bind_files(local, { target });
						continue;
					}
					edge(fi, f.file_id, sym, rel::Imports, imp.line, imp.reexport ? "export" : "import");
					bind_symbol(local, sym);
				}
				if (imp.wildcard) {
					for (auto& [n, id] : files[target].top_classes) bind_symbol(n, id);
					for (auto& [n, id] : files[target].top_functions) bind_symbol(n, id);
				}
				break;
			}
			case Lang::Java:
			case Lang::Kotlin: {
				std::string pkg = qualifier(imp.module, ".");
				std::string name = last_seg(imp.module);
				if (imp.wildcard) {
					auto it = by_package.find(imp.wildcard && imp.module.size() > 2 && imp.module.substr(imp.module.size() - 2) == ".*"
							? imp.module.substr(0, imp.module.size() - 2) : imp.module);
					if (it != by_package.end())
						for (int t : it->second) {
							for (auto& [n, id] : files[t].top_classes) bind_symbol(n, id);
							for (auto& [n, id] : files[t].top_functions) bind_symbol(n, id);
						}
					break;
				}
				std::string sym;
				auto it = by_package.find(pkg);
				if (it != by_package.end())
					for (int t : it->second)
						if (sym.empty()) sym = exported(t, name);
				if (!sym.empty()) {
					edge(fi, f.file_id, sym, rel::Imports, imp.line, "import");
					bind_symbol(imp.alias.empty() ? name : imp.alias, sym);
				} else edge(fi, f.file_id, make_id({ name }), rel::Imports, imp.line, "import");
				break;
			}
			case Lang::CSharp: {
				auto it = by_package.find(imp.module);
				if (it != by_package.end()) {
					std::string ns_id = "csharp_namespace:" + sha1_hex(imp.module).substr(0, 16);
					edge(fi, f.file_id, ns_id, rel::Imports, imp.line, "import");
					for (int t : it->second)
						for (auto& [n, id] : files[t].top_classes) bind_symbol(n, id);
				} else {
					// `using X = A.B.C;` of a class
					std::string sym;
					auto pit = by_package.find(qualifier(imp.module, "."));
					if (pit != by_package.end())
						for (int t : pit->second)
							if (sym.empty()) sym = exported(t, last_seg(imp.module));
					if (!sym.empty()) {
						edge(fi, f.file_id, sym, rel::Imports, imp.line, "import");
						bind_symbol(imp.alias.empty() ? last_seg(imp.module) : imp.alias, sym);
					} else edge(fi, f.file_id, make_id({ imp.module }), rel::Imports, imp.line, "import");
				}
				break;
			}
			case Lang::Php: {
				std::string pkg = qualifier(imp.module, "\\");
				std::string name = last_seg(imp.module);
				std::string sym;
				auto it = by_package.find(pkg);
				if (it != by_package.end())
					for (int t : it->second)
						if (sym.empty()) sym = exported(t, name);
				if (sym.empty()) sym = stub(make_id({ imp.module }), imp.module, f.lang);
				edge(fi, f.file_id, sym, rel::Imports, imp.line, "import");
				bind_symbol(imp.alias.empty() ? name : imp.alias, sym);
				break;
			}
			case Lang::C:
			case Lang::Cpp: {
				int target = imp.system ? -1 : c_resolve(f, imp.module);
				if (target >= 0) {
					edge(fi, f.file_id, files[target].file_id, rel::Imports, imp.line, "import");
					visible[fi].push_back(target);
				} else edge(fi, f.file_id, make_id({ file_stem(imp.module) }), rel::Imports, imp.line, "import");
				break;
			}
			case Lang::Go: {
				std::vector<int> pkg = go_resolve(imp.module);
				std::string alias = imp.alias.empty() ? last_seg(imp.module) : imp.alias;
				if (pkg.empty()) {
					edge(fi, f.file_id, make_id({ "go_pkg", imp.module }), rel::ImportsFrom, imp.line, "import");
					bind[alias]; // a known external package: not a variable
					continue;
				}
				for (int t : pkg) edge(fi, f.file_id, files[t].file_id, rel::ImportsFrom, imp.line, "import");
				if (imp.alias.empty() && !files[pkg[0]].package.empty()) alias = files[pkg[0]].package;
				if (alias != "_" && alias != ".") bind_files(alias, pkg);
				break;
			}
			case Lang::Rust: {
				auto [file, symbol] = rust_resolve(f, imp.module);
				if (file < 0) {
					std::string head = imp.module.substr(0, imp.module.find("::"));
					if (head != "std" && head != "core" && head != "alloc")
						edge(fi, f.file_id, make_id({ imp.module }), rel::ImportsFrom, imp.line, "import");
					break;
				}
				if (imp.wildcard) {
					edge(fi, f.file_id, files[file].file_id, rel::ImportsFrom, imp.line, "import");
					for (auto& [n, id] : files[file].top_classes) bind_symbol(n, id);
					for (auto& [n, id] : files[file].top_functions) bind_symbol(n, id);
					break;
				}
				std::string local = imp.alias.empty() ? last_seg(imp.module) : imp.alias;
				std::string sym = symbol.empty() ? std::string() : exported(file, symbol);
				if (!sym.empty()) {
					edge(fi, f.file_id, sym, rel::ImportsFrom, imp.line, "import");
					bind_symbol(local, sym);
				} else {
					edge(fi, f.file_id, files[file].file_id, rel::ImportsFrom, imp.line, "import");
					if (symbol.empty()) bind_files(local, { file });
				}
				break;
			}
			case Lang::Markdown: {
				std::string joined;
				int target = -1;
				std::string p = imp.module;
				if (!p.empty() && p[0] == '/') p.erase(0, 1);
				if (normalize_path(join(dir_of(f.rel), p), joined)) target = find_rel(joined);
				if (target < 0 && normalize_path(p, joined)) target = find_rel(joined);
				if (target < 0 && imp.wildcard) {
					// an Obsidian wikilink: the note of that name anywhere in the corpus (unique)
					std::string want = base_of(p);
					for (auto& [rel, idx] : by_rel)
						if (base_of(rel) == want) {
							if (target >= 0) { target = -1; break; }
							target = idx;
						}
				}
				if (target < 0 || target == fi) break;
				if (files[target].lang == Lang::Markdown) edge(fi, f.file_id, files[target].file_id, "references", imp.line);
				else edge(fi, imp.alias, files[target].file_id, "references", imp.line, "citation");
				break;
			}
			case Lang::Bash: {
				std::string p = imp.module;
				if (p.find('$') != std::string::npos) break;
				std::string joined;
				int target = -1;
				if (normalize_path(join(dir_of(f.rel), p), joined)) target = find_rel(joined);
				if (target < 0 && normalize_path(p, joined)) target = find_rel(joined);
				if (target < 0) break;
				edge(fi, f.file_id, files[target].file_id, rel::ImportsFrom, imp.line, "import");
				visible[fi].push_back(target);
				break;
			}
			default: break;
			}
		}
	}

	// the included / sourced files a file sees (transitively, depth-limited)
	void close_visible() {
		for (size_t i = 0; i < visible.size(); ++i) {
			std::vector<int> all;
			std::unordered_set<int> seen{ static_cast<int>(i) };
			std::vector<std::pair<int, int>> queue;
			for (int v : visible[i]) queue.emplace_back(v, 1);
			for (size_t q = 0; q < queue.size(); ++q) {
				auto [v, d] = queue[q];
				if (!seen.insert(v).second) continue;
				all.push_back(v);
				if (d < 4)
					for (int w : visible[v]) queue.emplace_back(w, d + 1);
			}
			visible[i] = std::move(all);
		}
	}

	// ---- lookups ----

	static bool same_family(Lang a, Lang b) { return family(a) == family(b); }

	// after the import passes the bindings no longer change: lookups are memoized (a C++ file sees
	// hundreds of headers through its includes)
	bool frozen = false;
	std::vector<std::unordered_map<int, int>> visible_pos;                              // file -> visible file -> order
	std::unordered_map<std::string, std::vector<std::pair<int, std::string>>> top_by_name; // built once frozen
	std::unordered_map<std::string, std::string> class_cache;

	std::string find_class(int fi, const std::string& name, const std::string& qual) {
		if (name.empty()) return {};
		if (!frozen) return find_class_uncached(fi, name, qual);
		std::string key = std::to_string(fi) + '\x1f' + qual + '\x1f' + name;
		auto it = class_cache.find(key);
		if (it != class_cache.end()) return it->second;
		std::string found = find_class_uncached(fi, name, qual);
		class_cache.emplace(std::move(key), found);
		return found;
	}

	std::string find_class_uncached(int fi, const std::string& name, const std::string& qual) {
		const FileFacts& f = files[fi];
		if (!qual.empty()) {
			std::string q = last_seg(qual);
			auto b = bindings[fi].find(q);
			if (b == bindings[fi].end()) b = bindings[fi].find(qual);
			if (b != bindings[fi].end()) {
				for (int t : b->second.files) {
					auto c = files[t].top_classes.find(name);
					if (c != files[t].top_classes.end()) return c->second;
				}
				if (!b->second.symbol.empty()) {
					auto m = members.find(b->second.symbol);
					if (m != members.end()) {
						auto c = m->second.find(name);
						if (c != m->second.end() && kind_of.count(c->second)) return c->second;
					}
				}
				if (!b->second.files.empty()) return {};
			}
		}
		auto own = f.top_classes.find(name);
		if (own != f.top_classes.end()) return own->second;
		auto b = bindings[fi].find(name);
		if (b != bindings[fi].end() && !b->second.symbol.empty()) return b->second.symbol;
		// same package / namespace / Go folder
		if (f.lang == Lang::Go) {
			auto d = by_dir.find(dir_of(f.rel));
			if (d != by_dir.end())
				for (int t : d->second) {
					auto c = files[t].top_classes.find(name);
					if (c != files[t].top_classes.end()) return c->second;
				}
		} else if (!f.package.empty()) {
			auto p = by_package.find(f.package);
			if (p != by_package.end())
				for (int t : p->second) {
					auto c = files[t].top_classes.find(name);
					if (c != files[t].top_classes.end()) return c->second;
				}
		}
		{
			// the first visible file (include order) declaring it: by name, then by position
			if (!frozen) {
				for (int t : visible[fi]) {
					auto c = files[t].top_classes.find(name);
					if (c != files[t].top_classes.end()) return c->second;
				}
			} else {
			if (visible_pos.size() != visible.size()) {
				visible_pos.assign(visible.size(), {});
				top_by_name.clear();
				for (int i = 0; i < static_cast<int>(files.size()); ++i)
					for (auto& [n, id] : files[i].top_classes) top_by_name[n].emplace_back(i, id);
			}
			auto& pos = visible_pos[fi];
			if (pos.empty() && !visible[fi].empty())
				for (int k = 0; k < static_cast<int>(visible[fi].size()); ++k) pos.emplace(visible[fi][k], k);
			auto cands = top_by_name.find(name);
			if (cands != top_by_name.end()) {
				int best = -1;
				const std::string* pick = nullptr;
				for (auto& [t, id] : cands->second) {
					auto p = pos.find(t);
					if (p != pos.end() && (best < 0 || p->second < best)) best = p->second, pick = &id;
				}
				if (pick) return *pick;
			}
			}
		}
		// unique in the corpus (graphify's corpus-wide stub rewire)
		auto all = classes_by_name.find(name);
		if (all != classes_by_name.end()) {
			std::string found;
			for (auto& [t, id] : all->second) {
				if (!same_family(files[t].lang, f.lang)) continue;
				if (!found.empty() && found != id) return {};
				found = id;
			}
			return found;
		}
		return {};
	}

	std::string member(const std::string& cls, const std::string& name, bool include_self = true) {
		std::vector<std::string> queue{ cls };
		std::unordered_set<std::string> seen;
		for (size_t q = 0; q < queue.size() && q < 32; ++q) {
			const std::string c = queue[q];
			if (!seen.insert(c).second) continue;
			if (q > 0 || include_self) {
				auto m = members.find(c);
				if (m != members.end()) {
					auto it = m->second.find(name);
					if (it != m->second.end()) return it->second;
				}
			}
			auto b = bases.find(c);
			if (b != bases.end())
				for (auto& base : b->second) queue.push_back(base);
		}
		return {};
	}

	std::string constructor_of(const std::string& cls, const std::string& class_name) {
		auto m = members.find(cls);
		if (m != members.end()) {
			for (const char* n : { "__init__", "constructor", "__construct", "initialize" }) {
				auto it = m->second.find(n);
				if (it != m->second.end()) return it->second;
			}
			auto it = m->second.find(class_name);
			if (it != m->second.end()) return it->second;
		}
		return cls;
	}

	// ---- 3. out-of-class definitions ----

	void resolve_out_of_class(int fi) {
		for (auto& [cls_name, method, line] : files[fi].out_of_class_methods) {
			std::string cls = find_class(fi, cls_name, "");
			if (cls.empty()) continue;
			edge(fi, cls, method, rel::Method, line);
			const Node* n = nullptr;
			for (auto& x : files[fi].local.nodes)
				if (x.id == method) n = &x;
			if (n) members[cls].emplace(plain_label(n->label), method);
		}
	}
	static std::string plain_label(const std::string& label) {
		std::string s = label;
		size_t colons = s.rfind("::");
		if (colons != std::string::npos) s = s.substr(colons + 2);
		if (!s.empty() && s[0] == '.') s.erase(0, 1);
		if (s.size() > 2 && s.compare(s.size() - 2, 2, "()") == 0) s.resize(s.size() - 2);
		return s;
	}

	// ---- 4. bases and type references ----

	// ---- C++ type references: graphify's ensure_named_node + _rewire_unique_stub_nodes ----
	struct CppStubRef {
		int file;
		std::string source, base, label, context;
		int line;
	};
	std::vector<CppStubRef> cpp_stub_refs;
	std::unordered_map<std::string, std::vector<std::string>> type_like_by_label; // real ids
	std::unordered_map<std::string, std::vector<std::string>> functions_by_label;
	std::unordered_map<std::string, std::string> qualified_of;                    // real C++ id -> ns::Name
	bool cpp_indexed = false;

	void index_cpp_types() {
		cpp_indexed = true;
		for (auto& f : files) {
			for (auto& [id, q] : f.cpp_qualified) qualified_of[id] = q;
			for (auto& n : f.local.nodes) {
				const std::string& l = n.label;
				if (n.kind == "file" || l.empty() || n.file_type != "code") continue;
				if (l.back() == ')') {
					// a top-level function `name()`
					if (l.size() > 2 && l.front() != '.' && l.find("::") == std::string::npos && l.find('.') == std::string::npos &&
						n.kind == "function")
						functions_by_label[l.substr(0, l.size() - 2)].push_back(n.id);
					continue;
				}
				if (l.front() == '.' || l.find('.') != std::string::npos) continue;
				type_like_by_label[l].push_back(n.id);
			}
		}
	}

	void cpp_ref(int fi, const NameRef& r) {
		FileFacts& f = files[fi];
		if (!cpp_indexed) index_cpp_types();
		const std::string& q = r.qualifier;
		if (q == "std" || q.rfind("std::", 0) == 0) {
			cpp_stub_refs.push_back({ fi, r.source, make_id({ "std", r.name }), r.name, r.context, r.line });
			return;
		}
		if (!q.empty()) {
			// a local declaration under the same qualifier
			std::string wanted = q + "::" + r.name;
			auto matches = [&](const std::string& known) {
				return known == wanted || (known.size() > wanted.size() && known.ends_with("::" + wanted));
			};
			auto lc = f.top_classes.find(r.name);
			if (lc != f.top_classes.end()) {
				auto k = f.cpp_qualified.find(lc->second);
				if (k != f.cpp_qualified.end() && matches(k->second)) {
					edge(fi, r.source, lc->second, "references", r.line, r.context.c_str());
					return;
				}
			}
			std::string target;
			auto it = type_like_by_label.find(r.name);
			if (it != type_like_by_label.end()) {
				int hits = 0;
				for (auto& id : it->second) {
					auto k = qualified_of.find(id);
					if (k != qualified_of.end() && matches(k->second)) ++hits, target = id;
				}
				if (hits != 1) target.clear();
			}
			if (!target.empty()) {
				edge(fi, r.source, target, "references", r.line, r.context.c_str());
				return;
			}
			std::string under = q;
			for (size_t p; (p = under.find("::")) != std::string::npos;) under.replace(p, 2, "_");
			std::string id = make_id({ "cpp_qualified", under, r.name, sha1_hex(wanted).substr(0, 8) });
			cpp_stub_refs.push_back({ fi, r.source, id, r.name, r.context, r.line });
			return;
		}
		// bare: this file's declaration (resolve_local), else a unique same-labelled definition anywhere
		auto it = type_like_by_label.find(r.name);
		std::string target;
		if (it != type_like_by_label.end() && it->second.size() == 1) target = it->second[0];
		if (target.empty()) {
			auto fn = functions_by_label.find(r.name);
			if (fn != functions_by_label.end() && fn->second.size() == 1) target = fn->second[0];
		}
		if (!target.empty()) {
			if (target != r.source) edge(fi, r.source, target, "references", r.line, r.context.c_str());
			return;
		}
		cpp_stub_refs.push_back({ fi, r.source, make_id({ r.name }), r.name, r.context, r.line });
	}

	// one stub per name; a name more than one file leaves unresolved becomes one stub per file,
	// salted with its path (graphify's _disambiguate_colliding_node_ids on sourceless stubs)
	void emit_cpp_stubs() {
		std::unordered_map<std::string, std::set<int>> users;
		for (auto& s : cpp_stub_refs) users[s.base].insert(s.file);
		for (auto& s : cpp_stub_refs) {
			std::string id = s.base;
			if (users[s.base].size() > 1 || real_ids.count(id)) id = make_id({ files[s.file].rel, s.base });
			if (!stubs.count(id)) {
				Node n;
				n.id = id;
				n.label = s.label;
				n.kind = "class";
				n.language = "cpp";
				stubs.emplace(id, std::move(n));
			}
			edge(s.file, s.source, id, "references", s.line, s.context.c_str());
		}
		cpp_stub_refs.clear();
	}

	void resolve_refs(int fi) {
		FileFacts& f = files[fi];
		for (auto& r : f.refs) {
			if (f.lang == Lang::Cpp && r.relation == "references") {
				cpp_ref(fi, r);
				continue;
			}
			std::string target = find_class(fi, r.name, r.qualifier);
			bool base = r.relation != "references";
			if (target.empty()) {
				if (!base) {
					if (f.lang == Lang::Go && !r.qualifier.empty()) {
						auto b = bindings[fi].find(r.qualifier);
						if (b != bindings[fi].end() && b->second.files.empty()) {
							std::string label = r.qualifier + "." + r.name;
							target = stub(make_id({ "go_type", label }), label, f.lang);
							edge(fi, r.source, target, "references", r.line, r.context.c_str());
						}
					}
					continue;
				}
				bool stubs_ok = f.lang == Lang::Python || f.lang == Lang::JavaScript || f.lang == Lang::TypeScript ||
					f.lang == Lang::Tsx || f.lang == Lang::Ruby || f.lang == Lang::Php || f.lang == Lang::Cpp;
				if (!stubs_ok) continue;
				target = stub(make_id({ r.name }), r.name, f.lang);
			}
			if (target == r.source) continue;
			const char* relation = rel::Inherits;
			if (!base) relation = "references";
			else if (r.relation == rel::Implements) relation = rel::Implements;
			else if (r.relation == "base" || r.relation == "kotlin_base") {
				auto k = kind_of.find(target);
				bool iface = k != kind_of.end() ? k->second == "interface"
					: (r.name.size() > 1 && r.name[0] == 'I' && std::isupper(static_cast<unsigned char>(r.name[1])));
				relation = iface ? rel::Implements : rel::Inherits;
			}
			edge(fi, r.source, target, relation, r.line, r.context.c_str());
			if (base) bases[r.source].push_back(target);
		}
	}

	void collect_local_bases() {
		for (size_t fi = 0; fi < files.size(); ++fi)
			for (auto& e : files[fi].local.edges)
				if (e.relation == rel::Inherits || e.relation == rel::Implements) bases[e.source].push_back(e.target);
	}

	// ---- 5. calls ----

	bool is_self(Lang l, const std::string& r) const {
		switch (l) {
		case Lang::Python: return r == "self" || r == "cls";
		case Lang::Ruby: return r == "self";
		case Lang::Php: return r == "$this" || r == "self" || r == "static";
		case Lang::Rust: return r == "self";
		default: return r == "this";
		}
	}

	void resolve_calls(int fi) {
		FileFacts& f = files[fi];
		std::unordered_map<std::string, std::unordered_map<std::string, const VarType*>> vars;
		for (auto& v : f.vars) vars[v.scope].emplace(v.var, &v);
		bool implicit_this = f.lang == Lang::Java || f.lang == Lang::CSharp || f.lang == Lang::Cpp || f.lang == Lang::Kotlin ||
			f.lang == Lang::Ruby;
		for (auto& c : f.calls) {
			std::string target;
			const char* confidence = conf::Extracted;
			double score = 1.0;
			std::string cls = c.caller_class;
			if (cls.empty() && !c.owner_name.empty()) cls = find_class(fi, c.owner_name, "");
			auto& bind = bindings[fi];
			if (c.is_new) {
				std::string k = find_class(fi, c.name, c.receiver);
				if (!k.empty()) target = constructor_of(k, c.name);
			} else if (c.receiver.empty()) {
				auto b = bind.find(c.name);
				if (b != bind.end() && !b->second.symbol.empty()) {
					target = b->second.symbol;
					if (kind_of.count(target)) target = constructor_of(target, c.name);
				}
				if (target.empty() && !cls.empty() && implicit_this) {
					target = member(cls, c.name);
					if (!target.empty()) confidence = conf::Inferred, score = 0.85;
				}
				if (target.empty() && f.lang == Lang::Go) {
					auto d = by_dir.find(dir_of(f.rel));
					if (d != by_dir.end())
						for (int t : d->second) {
							if (t == fi) continue;
							auto fn = files[t].top_functions.find(c.name);
							if (fn != files[t].top_functions.end()) { target = fn->second; break; }
						}
					if (!target.empty()) confidence = conf::Inferred, score = 0.85;
				}
				if (target.empty() && (f.lang == Lang::C || f.lang == Lang::Cpp || f.lang == Lang::Bash)) {
					for (int t : visible[fi]) {
						auto fn = files[t].top_functions.find(c.name);
						if (fn != files[t].top_functions.end()) { target = fn->second; break; }
					}
					if (target.empty() && f.lang != Lang::Bash) {
						auto all = functions_by_name.find(c.name);
						if (all != functions_by_name.end()) {
							std::string found;
							bool unique = true;
							for (auto& [t, id] : all->second) {
								if (!same_family(files[t].lang, f.lang) || t == fi) continue;
								if (!found.empty() && found != id) unique = false;
								found = id;
							}
							if (unique) target = found;
						}
						if (!target.empty()) confidence = conf::Inferred, score = 0.85;
					}
				}
				if (target.empty() && (f.lang == Lang::Python || f.lang == Lang::Kotlin || f.lang == Lang::Rust) &&
					!c.name.empty() && std::isupper(static_cast<unsigned char>(c.name[0]))) {
					std::string k = find_class(fi, c.name, "");
					if (!k.empty()) target = constructor_of(k, c.name);
				}
				if (target.empty() && (f.lang == Lang::Java || f.lang == Lang::Kotlin) && !f.package.empty()) {
					auto p = by_package.find(f.package);
					if (p != by_package.end())
						for (int t : p->second) {
							auto fn = files[t].top_functions.find(c.name);
							if (fn != files[t].top_functions.end()) { target = fn->second; break; }
						}
				}
			} else if (is_self(f.lang, c.receiver) || c.receiver == "super" || (f.lang == Lang::Java && c.receiver == "super")) {
				if (!cls.empty()) {
					target = member(cls, c.name, c.receiver != "super");
					if (!target.empty()) confidence = conf::Inferred, score = 0.85;
				}
			} else {
				auto b = bind.find(c.receiver);
				if (b != bind.end() && (!b->second.files.empty() || !b->second.symbol.empty())) {
					for (int t : b->second.files) {
						auto fn = files[t].top_functions.find(c.name);
						if (fn != files[t].top_functions.end()) { target = fn->second; break; }
						auto k = files[t].top_classes.find(c.name);
						if (k != files[t].top_classes.end()) { target = constructor_of(k->second, c.name); break; }
					}
					if (target.empty() && !b->second.symbol.empty()) target = member(b->second.symbol, c.name);
				} else if (b == bind.end()) {
					bool type_like = !c.receiver.empty() &&
						(std::isupper(static_cast<unsigned char>(c.receiver[0])) || f.lang == Lang::Cpp || f.lang == Lang::Php) &&
						c.receiver.find_first_of("()[] ") == std::string::npos;
					std::string via_type;
					if (type_like) {
						std::string qual = f.lang == Lang::Cpp ? qualifier(c.receiver, "::") : std::string();
						std::string k = find_class(fi, last_seg(c.receiver), qual);
						if (!k.empty()) {
							target = member(k, c.name);
							via_type = k;
						}
					}
					if (target.empty() && via_type.empty()) {
						const VarType* vt = nullptr;
						// the function's locals, then the class's fields (its bases' too)
						std::vector<std::string> scopes{ c.caller };
						if (!cls.empty()) {
							scopes.push_back(cls);
							auto b2 = bases.find(cls);
							if (b2 != bases.end()) scopes.insert(scopes.end(), b2->second.begin(), b2->second.end());
						}
						for (auto& scope : scopes) {
							if (vt) break;
							for (auto* table : { &vars, &class_vars }) {
								auto vs = table->find(scope);
								if (vs == table->end()) continue;
								auto v = vs->second.find(c.receiver);
								if (v != vs->second.end()) { vt = v->second; break; }
							}
						}
						if (vt) {
							{
								std::string k = find_class(fi, vt->type, vt->qualifier);
								if (!k.empty()) {
									target = member(k, c.name);
									confidence = conf::Inferred;
									score = 0.85;
								}
							}
						}
					}
				}
			}
			if (!target.empty()) edge(fi, c.caller, target, rel::Calls, c.line, "call", confidence, score);
		}
	}

	// ---- 6. uses, dispatches_to ----

	void resolve_uses(int fi) {
		FileFacts& f = files[fi];
		if (f.lang != Lang::Python) return;
		for (auto& [owner, names] : f.name_uses) {
			for (auto& [name, line, non_call] : names) {
				auto b = bindings[fi].find(name);
				if (b == bindings[fi].end() || b->second.symbol.empty() || b->second.symbol == owner) continue;
				if (!non_call && !kind_of.count(b->second.symbol)) continue; // a function only called: a `calls` edge
				edge(fi, owner, b->second.symbol, rel::Uses, line, "", conf::Inferred, 0.95, 0.8);
			}
		}
	}

	void resolve_dispatch(int fi) {
		FileFacts& f = files[fi];
		if (f.lang != Lang::CSharp && f.lang != Lang::Java && f.lang != Lang::Kotlin) return;
		for (auto& [cls, kind] : f.class_kind) {
			(void)kind;
			auto b = bases.find(cls);
			if (b == bases.end()) continue;
			int line = 1;
			for (auto& n : f.local.nodes)
				if (n.id == cls) line = n.line;
			for (auto& base : b->second) {
				auto k = kind_of.find(base);
				if (k == kind_of.end() || k->second != "interface") continue;
				auto im = members.find(base);
				auto cm = members.find(cls);
				if (im == members.end() || cm == members.end()) continue;
				std::vector<std::pair<std::string, std::string>> sorted(im->second.begin(), im->second.end());
				std::sort(sorted.begin(), sorted.end());
				for (auto& [name, iface_method] : sorted) {
					auto impl = cm->second.find(name);
					if (impl == cm->second.end()) continue;
					edge(fi, iface_method, impl->second, "dispatches_to", line, "call", conf::Inferred, 0.85);
				}
			}
		}
	}

	// ---- 7. Odin: tests ----

	void resolve_tests(std::unordered_map<std::string, const Node*>& nodes_by_id) {
		// test functions -> what they call whose name they carry
		for (size_t fi = 0; fi < files.size(); ++fi) {
			std::vector<Edge> add;
			auto scan = [&](const std::vector<Edge>& edges) {
				for (auto& e : edges) {
					if (e.relation != rel::Calls) continue;
					auto s = nodes_by_id.find(e.source);
					auto t = nodes_by_id.find(e.target);
					if (s == nodes_by_id.end() || t == nodes_by_id.end() || s->second->kind != "test") continue;
					std::string test_name = plain_name(s->second->label);
					if (test_name.rfind("test", 0) == 0) test_name = test_name.substr(4);
					std::string target_name = plain_name(t->second->label);
					if (target_name.size() < 3 || test_name.find(target_name) == std::string::npos) continue;
					add.push_back(e);
				}
			};
			scan(files[fi].local.edges);
			scan(out_edges[fi]);
			for (auto& e : add) edge(static_cast<int>(fi), e.source, e.target, rel::Tests, std::atoi(e.source_location.c_str() + 1), "test", conf::Inferred, 0.9);
		}
		// test files -> the file they test, by name
		std::unordered_map<std::string, std::vector<int>> by_base;
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			if (is_test_path(files[i].rel)) continue;
			std::string b = base_of(files[i].stem);
			std::transform(b.begin(), b.end(), b.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			by_base[b].push_back(i);
		}
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			if (!is_test_path(files[i].rel)) continue;
			std::string b = base_of(files[i].stem);
			std::transform(b.begin(), b.end(), b.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
			for (const char* suffix : { ".test", ".spec", "_test", "_spec", "tests", "test" }) {
				size_t n = std::strlen(suffix);
				if (b.size() > n && b.compare(b.size() - n, n, suffix) == 0) { b.resize(b.size() - n); break; }
			}
			if (b.rfind("test_", 0) == 0) b = b.substr(5);
			while (!b.empty() && (b.back() == '_' || b.back() == '.' || b.back() == '-')) b.pop_back();
			auto it = by_base.find(b);
			if (it == by_base.end()) continue;
			int pick = -1;
			std::string d = dir_of(files[i].rel);
			for (int t : it->second) {
				if (!same_family(files[t].lang, files[i].lang)) continue;
				if (dir_of(files[t].rel) == d) { pick = t; break; }
				if (pick < 0) pick = t;
				else pick = -2;
			}
			if (pick >= 0) edge(i, files[i].file_id, files[pick].file_id, rel::Tests, 1, "test", conf::Inferred, 0.8);
		}
	}
};

} // namespace

Extraction resolve_corpus(std::vector<FileFacts>& files, const std::filesystem::path& root) {
	CorpusIndex c(files, root);
	c.disambiguate();
	c.index();
	for (size_t i = 0; i < files.size(); ++i)
		for (auto& e : files[i].local.edges) c.edge_keys.insert(e.source + '\x1f' + e.target + '\x1f' + e.relation);
	// imports twice: the second pass sees the names re-exported by files resolved later
	for (int pass = 0; pass < 2; ++pass)
		for (int i = 0; i < static_cast<int>(files.size()); ++i) {
			if (pass == 1) {
				// only the bindings gain: edges are deduplicated by their keys
				c.resolve_imports(i);
				continue;
			}
			c.resolve_imports(i);
		}
	c.close_visible();
	c.collect_local_bases();
	c.frozen = true;
	for (int i = 0; i < static_cast<int>(files.size()); ++i) c.resolve_out_of_class(i);
	for (int i = 0; i < static_cast<int>(files.size()); ++i) c.resolve_refs(i);
	c.emit_cpp_stubs();
	for (int i = 0; i < static_cast<int>(files.size()); ++i) c.resolve_calls(i);
	for (int i = 0; i < static_cast<int>(files.size()); ++i) c.resolve_uses(i);
	for (int i = 0; i < static_cast<int>(files.size()); ++i) c.resolve_dispatch(i);

	Extraction out;
	std::unordered_map<std::string, const Node*> by_id;
	for (auto& f : files)
		for (auto& n : f.local.nodes) by_id.emplace(n.id, &n);
	c.resolve_tests(by_id);
	size_t node_count = c.stubs.size(), edge_count = 0;
	for (size_t i = 0; i < files.size(); ++i) {
		node_count += files[i].local.nodes.size();
		edge_count += files[i].local.edges.size() + c.out_edges[i].size();
	}
	out.nodes.reserve(node_count);
	out.edges.reserve(edge_count);
	for (size_t i = 0; i < files.size(); ++i) {
		for (auto& n : files[i].local.nodes) out.nodes.push_back(std::move(n));
		for (auto& e : files[i].local.edges) out.edges.push_back(std::move(e));
		for (auto& e : c.out_edges[i]) out.edges.push_back(std::move(e));
		for (auto& s : files[i].local.failed_sources) out.failed_sources.push_back(s);
	}
	for (auto& [id, n] : c.stubs) out.nodes.push_back(std::move(n));
	return out;
}

Extraction extract(const std::filesystem::path& root, const std::vector<std::string>& rels, unsigned threads) {
	std::vector<FileFacts> facts(rels.size());
	std::atomic<size_t> next{ 0 };
	auto root_u8 = std::filesystem::absolute(root).lexically_normal().filename().u8string();
	if (root_u8.empty()) root_u8 = std::filesystem::absolute(root).lexically_normal().parent_path().filename().u8string();
	std::string root_name(reinterpret_cast<const char*>(root_u8.data()), root_u8.size());
	auto started = std::chrono::steady_clock::now();
	if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
	threads = std::min<unsigned>(threads, static_cast<unsigned>(std::max<size_t>(1, rels.size())));
	auto work = [&] {
		for (;;) {
			size_t i = next.fetch_add(1);
			if (i >= rels.size()) return;
			const std::string& rel = rels[i];
			Lang lang = lang_from_name(language_of(rel));
			if (lang == Lang::None) {
				// documents: graphify's structural Markdown pass (headings, links) runs with the code
				std::string lower = rel;
				std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
				for (const char* ext : { ".md", ".mdx", ".qmd", ".markdown" }) {
					size_t n = std::strlen(ext);
					if (lower.size() > n && lower.compare(lower.size() - n, n, ext) == 0) lang = Lang::Markdown;
				}
			}
			std::string text;
			std::ifstream in(root / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(rel.data()), rel.size())), std::ios::binary);
			if (in) {
				in.seekg(0, std::ios::end);
				auto size = static_cast<std::streamoff>(in.tellg());
				// generated / minified giants: graphify skips them too (the graph gains nothing)
				if (size > 0 && size <= 4 * 1024 * 1024) {
					text.resize(static_cast<size_t>(size));
					in.seekg(0);
					in.read(text.data(), size);
				}
			}
			if (lang == Lang::None) {
				facts[i].rel = rel;
				facts[i].failed = true;
				continue;
			}
			facts[i] = extract_facts(rel, lang, text, root_name);
		}
	};
	std::vector<std::thread> pool;
	for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
	work();
	for (auto& t : pool) t.join();
	facts.erase(std::remove_if(facts.begin(), facts.end(), [](const FileFacts& f) { return f.lang == Lang::None; }), facts.end());
	auto parsed = std::chrono::steady_clock::now();
	Extraction out = resolve_corpus(facts, root);
	if (std::getenv("ODIN_GRAPH_TIMING"))
		std::fprintf(stderr, "graph extract: parse %.2fs on %u threads, resolve %.2fs\n",
			std::chrono::duration<double>(parsed - started).count(), threads,
			std::chrono::duration<double>(std::chrono::steady_clock::now() - parsed).count());
	return out;
}

} // namespace ed::graph
