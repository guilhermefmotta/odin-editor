// The code graph's extraction (src/graph: detect, ids, extract, resolve), the native port of
// graphify's AST pass: per-language fixtures (tests/fixtures/graph/<lang>) whose expected nodes and
// edges were read from graphify 0.9 itself, graphify's own worked example (httpx) when its sources
// are around, determinism, and a speed check.
//
// `editor_unit_graph_extract_tests --dump <folder> <out.json>` writes the extraction of a folder as
// graphify-style JSON ({nodes, edges}) to compare with `graphify extract` by hand.
#include "graph/extract.hpp"
#include "graph/graph.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                  \
	do {                                                                                  \
		++g_checks;                                                                       \
		if (!(condition)) {                                                               \
			++g_failures;                                                                 \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                 \
	} while (0)

namespace fs = std::filesystem;
using namespace ed::graph;

Extraction run_dir(const fs::path& root) {
	auto t0 = std::chrono::steady_clock::now();
	Corpus c = detect(root);
	auto t1 = std::chrono::steady_clock::now();
	std::vector<std::string> files = c.code;
	for (auto& d : c.documents) // graphify's structural Markdown pass runs with the code
		if (d.ends_with(".md") || d.ends_with(".mdx") || d.ends_with(".qmd") || d.ends_with(".markdown")) files.push_back(d);
	Extraction x = extract(root, files);
	auto t2 = std::chrono::steady_clock::now();
	if (std::getenv("ODIN_GRAPH_TIMING"))
		std::fprintf(stderr, "detect %.2fs extract %.2fs (%zu files)\n", std::chrono::duration<double>(t1 - t0).count(),
			std::chrono::duration<double>(t2 - t1).count(), files.size());
	return x;
}

const Node* node(const Extraction& x, const std::string& id) {
	for (auto& n : x.nodes)
		if (n.id == id) return &n;
	return nullptr;
}
const Edge* edge(const Extraction& x, const std::string& s, const std::string& rel, const std::string& t) {
	for (auto& e : x.edges)
		if (e.source == s && e.target == t && e.relation == rel) return &e;
	return nullptr;
}
bool has_node(const Extraction& x, const std::string& id, const std::string& label, const std::string& location) {
	const Node* n = node(x, id);
	if (!n) std::fprintf(stderr, "  missing node %s\n", id.c_str());
	else if (n->label != label || n->source_location != location)
		std::fprintf(stderr, "  node %s: label '%s' at %s\n", id.c_str(), n->label.c_str(), n->source_location.c_str());
	return n && n->label == label && n->source_location == location;
}
bool has_edge(const Extraction& x, const std::string& s, const std::string& rel, const std::string& t,
	const std::string& confidence = "", const std::string& location = "") {
	const Edge* e = edge(x, s, rel, t);
	if (!e) {
		std::fprintf(stderr, "  missing edge %s -%s-> %s\n", s.c_str(), rel.c_str(), t.c_str());
		return false;
	}
	if (!confidence.empty() && e->confidence != confidence) {
		std::fprintf(stderr, "  edge %s -%s-> %s is %s\n", s.c_str(), rel.c_str(), t.c_str(), e->confidence.c_str());
		return false;
	}
	if (!location.empty() && e->source_location != location) {
		std::fprintf(stderr, "  edge %s -%s-> %s at %s\n", s.c_str(), rel.c_str(), t.c_str(), e->source_location.c_str());
		return false;
	}
	return true;
}

std::string fixture(const char* lang) { return std::string(GRAPH_FIXTURES) + "/" + lang; }

void test_ids() {
	CHECK(make_id({ "pkg/__init__" }) == "pkg_init");
	CHECK(make_id({ "src/shape", "Square::area" }) == "src_shape_square_area");
	CHECK(make_id({ "auth", "Auth", "auth_flow" }) == "auth_auth_auth_flow");
	CHECK(normalize_id("__Foo--Bar__") == "foo_bar");
	CHECK(normalize_id("CaféOrder") == "caféorder");
	CHECK(normalize_id("İ") != "");
	CHECK(normalize_id(normalize_id("Über.Straße")) == normalize_id("Über.Straße"));
	CHECK(file_stem("a/b.test.js") == "a/b.test");
	CHECK(file_stem(".bashrc") == ".bashrc");
	CHECK(language_of("x/y.tsx") == "tsx");
	CHECK(language_of("k.kts") == "kotlin");
	CHECK(language_of("README.md").empty());
	CHECK(is_test_path("tests/test_service.py"));
	CHECK(is_test_path("util/util_test.go"));
	CHECK(is_test_path("src/a.spec.ts"));
	CHECK(is_test_path("src/DogTest.java"));
	CHECK(!is_test_path("src/contest.py"));
}

void test_python() {
	Extraction x = run_dir(fixture("python"));
	CHECK(has_node(x, "pkg_models", "models.py", "L1"));
	CHECK(has_node(x, "pkg_models_base", "Base", "L6"));
	CHECK(has_node(x, "pkg_models_base_save", ".save()", "L7"));
	CHECK(has_node(x, "pkg_models_user_init", ".__init__()", "L14"));
	CHECK(has_node(x, "pkg_models_format_name", "format_name()", "L21"));
	CHECK(has_node(x, "pkg_models_rationale_1", "Data models for the shop.", "L1"));
	CHECK(has_node(x, "pkg_models_rationale_22", "# NOTE: names are trimmed before display", "L22"));
	CHECK(has_node(x, "pkg_init", "__init__.py", "L1"));
	CHECK(has_edge(x, "pkg_models", "contains", "pkg_models_base", "EXTRACTED", "L6"));
	CHECK(has_edge(x, "pkg_models_user", "inherits", "pkg_models_base", "EXTRACTED", "L11"));
	CHECK(has_edge(x, "pkg_models_user", "method", "pkg_models_user_greet"));
	CHECK(has_edge(x, "pkg_models_user_greet", "calls", "pkg_models_format_name", "EXTRACTED", "L18"));
	CHECK(has_edge(x, "pkg_models", "imports", "json", "EXTRACTED", "L2"));
	CHECK(has_edge(x, "pkg_models", "imports_from", "dataclasses"));
	CHECK(has_edge(x, "pkg_service", "imports_from", "pkg_models", "EXTRACTED", "L1"));
	CHECK(has_edge(x, "pkg_service", "imports", "pkg_models_user", "EXTRACTED", "L1"));
	CHECK(has_edge(x, "pkg_service", "imports_from", "pkg_init", "EXTRACTED", "L2"));
	CHECK(has_edge(x, "pkg_init", "re_exports", "pkg_models"));
	CHECK(has_edge(x, "pkg_service_create_user", "calls", "pkg_models_user_init", "EXTRACTED", "L6"));
	CHECK(has_edge(x, "pkg_service_shout", "calls", "pkg_models_format_name", "EXTRACTED", "L12"));
	CHECK(has_edge(x, "pkg_service_create_user", "references", "pkg_models_user", "EXTRACTED", "L5"));
	CHECK(has_edge(x, "pkg_service_create_user", "uses", "pkg_models_user", "INFERRED", "L5"));
	CHECK(has_edge(x, "tests_test_service_test_create_user", "calls", "pkg_service_create_user", "EXTRACTED", "L5"));
	CHECK(has_edge(x, "pkg_models_rationale_1", "rationale_for", "pkg_models"));
	// Odin: tests
	const Node* t = node(x, "tests_test_service_test_create_user");
	CHECK(t && t->kind == "test" && t->language == "python" && t->line == 4 && t->end_line == 6);
	CHECK(has_edge(x, "tests_test_service_test_create_user", "tests", "pkg_service_create_user", "INFERRED"));
	CHECK(has_edge(x, "tests_test_service", "tests", "pkg_service", "INFERRED"));
	// a local's type found from its constructor: the inherited method, INFERRED
	CHECK(has_edge(x, "pkg_service_create_user", "calls", "pkg_models_base_save", "INFERRED", "L7"));
}

void test_js_ts() {
	Extraction js = run_dir(fixture("js"));
	CHECK(has_node(js, "src_util_counter_constructor", ".constructor()", "L6"));
	CHECK(has_node(js, "src_util_add", "add()", "L1"));
	CHECK(has_edge(js, "src_main", "imports_from", "src_util", "EXTRACTED", "L1"));
	CHECK(has_edge(js, "src_main", "imports", "src_util_counter"));
	CHECK(has_edge(js, "src_main", "imports_from", "ref_path", "EXTRACTED", "L2"));
	CHECK(has_edge(js, "src_util_counter_inc", "calls", "src_util_add", "EXTRACTED", "L10"));
	CHECK(has_edge(js, "src_main_run", "calls", "src_util_add", "EXTRACTED", "L7"));
	CHECK(has_edge(js, "src_main_run", "calls", "src_util_counter_constructor", "EXTRACTED", "L5"));
	CHECK(has_edge(js, "src_main_run", "calls", "src_util_counter_inc", "INFERRED", "L6"));

	Extraction ts = run_dir(fixture("ts"));
	CHECK(has_node(ts, "src_shapes_shape", "Shape", "L1"));
	CHECK(has_node(ts, "src_shapes_shape_area", ".area()", "L2"));
	CHECK(has_edge(ts, "src_shapes_circle", "implements", "src_shapes_shape", "EXTRACTED", "L5"));
	CHECK(has_edge(ts, "src_shapes_circle_area", "calls", "src_shapes_square", "EXTRACTED", "L8"));
	CHECK(has_edge(ts, "src_app_app", "calls", "src_app_badge", "EXTRACTED", "L9"));  // JSX <Badge />
	CHECK(has_edge(ts, "src_app_badge", "calls", "src_shapes_square", "EXTRACTED", "L4"));
	CHECK(has_edge(ts, "src_app_app", "calls", "src_shapes_circle_constructor", "EXTRACTED", "L8"));
	CHECK(has_edge(ts, "src_app_app", "calls", "src_shapes_circle_area", "INFERRED", "L9"));
}

void test_go() {
	Extraction x = run_dir(fixture("go"));
	CHECK(has_node(x, "main", "main.go", "L1"));
	CHECK(has_node(x, "main_main", "main()", "L9"));
	CHECK(has_node(x, "util_util_clean", "Clean()", "L6"));
	CHECK(has_node(x, "util_store", "Store", "L10"));
	CHECK(has_node(x, "util_store_add", ".Add()", "L14"));
	CHECK(has_edge(x, "util_store", "method", "util_store_add"));
	CHECK(has_edge(x, "main", "imports_from", "util_util", "EXTRACTED", "L6"));
	CHECK(has_edge(x, "main", "imports_from", "util_util_test"));
	CHECK(has_edge(x, "main", "imports_from", "go_pkg_fmt"));
	CHECK(has_edge(x, "util_store_add", "calls", "util_util_clean", "EXTRACTED", "L15"));
	CHECK(has_edge(x, "main_main", "calls", "util_util_clean", "EXTRACTED", "L12"));
	CHECK(has_edge(x, "main_main", "calls", "util_store_add", "INFERRED", "L11"));
	CHECK(has_edge(x, "util_util_test_testclean", "calls", "util_util_clean", "INFERRED", "L6"));
	CHECK(has_edge(x, "util_util_test_testclean", "references", "go_type_testing_t"));
	const Node* t = node(x, "util_util_test_testclean");
	CHECK(t && t->kind == "test");
}

// graphify's C++ reference model (checked against graphify on this fixture): std:: stubs salted per
// file when several files name them, forward declarations as nodes, a definition folded onto its
// header declaration, template arguments as generic_arg
void test_cpp_refs() {
	Extraction x = run_dir(fixture("cpp_refs"));
	CHECK(has_node(x, "src_a_editorapp", "EditorApp", "L6"));
	CHECK(has_node(x, "src_a_hpp_std_string", "string", ""));
	CHECK(has_node(x, "src_b_cpp_std_string", "string", ""));
	CHECK(has_node(x, "std_unique_ptr", "unique_ptr", ""));
	CHECK(has_node(x, "other", "Other", ""));
	CHECK(has_node(x, "src_a_panel_add", ".add()", "L12"));
	CHECK(!node(x, "src_a_cpp_src_a_panel_add"));
	CHECK(has_node(x, "src_a_hpp_src_a_panel_make", ".make()", "L13"));
	CHECK(!node(x, "src_a_cpp_src_a_panel_make"));
	CHECK(has_node(x, "src_a_item_count", "count", "L7"));
	CHECK(!node(x, "src_a_panel_app"));
	CHECK(has_edge(x, "src_a_cpp_src_a", "contains", "src_a_panel_add", "EXTRACTED", "L4"));
	CHECK(has_edge(x, "src_a_panel_add", "references", "src_a_cpp_std_vector"));
	CHECK(has_edge(x, "src_a_hpp_src_a_panel_make", "references", "src_a_timer"));
	CHECK(has_edge(x, "src_a_panel_panel", "references", "src_a_editorapp"));
	CHECK(has_edge(x, "src_b_label", "references", "src_a_panel"));
	CHECK(has_edge(x, "src_a_hpp_src_a_panel_stop", "calls", "src_a_timer_tick"));
	const Edge* g = edge(x, "src_a_panel", "references", "src_a_timer");
	CHECK(g && g->context == "generic_arg");
}

void test_c_cpp() {
	Extraction x = run_dir(fixture("cpp"));
	CHECK(has_node(x, "src_shape_cpp_src_shape", "shape.cpp", "L1"));
	CHECK(has_node(x, "src_shape_hpp_src_shape", "shape.hpp", "L1"));
	CHECK(has_node(x, "src_shape_shape", "Shape", "L5"));
	CHECK(has_node(x, "src_shape_shape_area", ".area()", "L8"));
	CHECK(has_node(x, "src_shape_square_square", ".Square()", "L13"));
	CHECK(has_node(x, "src_shape_hpp_src_shape_square_area", ".area()", "L14"));
	CHECK(has_node(x, "src_shape_cpp_src_shape_square_area", "Square::area()", "L4"));
	CHECK(has_node(x, "src_shape_twice", "twice()", "L8"));
	CHECK(has_node(x, "src_shape_square_side", "side_", "L16"));
	CHECK(has_edge(x, "src_shape_square", "inherits", "src_shape_shape", "EXTRACTED", "L11"));
	CHECK(has_edge(x, "src_shape_square", "method", "src_shape_cpp_src_shape_square_area"));
	CHECK(has_edge(x, "src_shape_square", "defines", "src_shape_square_side"));
	CHECK(has_edge(x, "src_main", "imports", "src_shape_hpp_src_shape", "EXTRACTED", "L2"));
	CHECK(has_edge(x, "src_main", "imports", "cstdio"));
	CHECK(has_edge(x, "src_shape_cpp_src_shape_square_area", "calls", "src_shape_twice", "EXTRACTED", "L5"));
	CHECK(has_edge(x, "src_main_main", "calls", "src_main_report", "EXTRACTED", "L10"));
	CHECK(has_edge(x, "src_main_report", "references", "src_shape_shape"));
	CHECK(has_edge(x, "src_main_report", "calls", "src_shape_shape_area", "INFERRED", "L5"));

	Extraction c = run_dir(fixture("c"));
	CHECK(has_node(c, "list_c_list", "list.c", "L1"));
	CHECK(has_node(c, "list_h_list", "list.h", "L1"));
	CHECK(has_node(c, "list_step", "step()", "L4"));
	CHECK(has_edge(c, "list_c_list", "imports", "list_h_list"));
	CHECK(has_edge(c, "list_c_list", "imports", "stdlib"));
	CHECK(has_edge(c, "list_list_len", "calls", "list_step", "EXTRACTED", "L8"));
}

void test_other_languages() {
	Extraction rs = run_dir(fixture("rust"));
	CHECK(has_node(rs, "src_lib_area", "Area", "L4"));
	CHECK(has_node(rs, "src_lib_area_area", ".area()", "L5"));
	CHECK(has_node(rs, "src_shapes_circle_new", ".new()", "L14"));
	CHECK(has_edge(rs, "src_lib", "imports_from", "src_shapes_circle", "EXTRACTED", "L2"));
	CHECK(has_edge(rs, "src_shapes", "imports_from", "src_lib_area", "EXTRACTED", "L1"));
	CHECK(has_edge(rs, "src_shapes_circle", "implements", "src_lib_area", "EXTRACTED", "L7"));
	CHECK(has_edge(rs, "src_lib_total", "calls", "src_lib_helper", "EXTRACTED", "L9"));
	CHECK(has_edge(rs, "src_lib_total", "references", "src_shapes_circle"));

	Extraction java = run_dir(fixture("java"));
	CHECK(has_node(java, "com_acme_dog_dog", "Dog", "L5"));
	CHECK(has_node(java, "com_acme_dog_dog_compareto", ".compareTo()", "L10"));
	CHECK(has_edge(java, "com_acme_dog_dog", "inherits", "com_acme_animal_animal", "EXTRACTED", "L5"));
	CHECK(has_edge(java, "com_acme_animal_animal_speak", "calls", "com_acme_animal_animal_name", "EXTRACTED", "L7"));
	CHECK(has_edge(java, "com_acme_dog_dog_make", "calls", "com_acme_dog_dog"));
	CHECK(has_edge(java, "com_acme_dog", "imports", "list"));
	CHECK(has_edge(java, "com_acme_dog_dog_compareto", "references", "com_acme_dog_dog"));

	Extraction cs = run_dir(fixture("csharp"));
	CHECK(has_node(cs, "shop_acme_shop_irepo", "IRepo", "L6"));
	CHECK(has_node(cs, "shop_acme_shop_order_tax", ".Tax()", "L14"));
	CHECK(has_edge(cs, "shop_acme_shop_memrepo", "implements", "shop_acme_shop_irepo", "EXTRACTED", "L17"));
	CHECK(has_edge(cs, "shop_acme_shop_order_total", "calls", "shop_acme_shop_order_tax", "EXTRACTED", "L13"));
	CHECK(has_edge(cs, "shop_acme_shop_memrepo_save", "calls", "shop_acme_shop_order_total", "INFERRED", "L19"));
	CHECK(has_edge(cs, "shop_acme_shop_irepo_save", "dispatches_to", "shop_acme_shop_memrepo_save", "INFERRED"));
	CHECK(has_edge(cs, "shop", "imports", "system_collections_generic"));

	Extraction rb = run_dir(fixture("ruby"));
	CHECK(has_node(rb, "lib_greeter_shop_greeter", "Shop::Greeter", "L4"));
	CHECK(has_node(rb, "lib_greeter_shop_greeter_valid_pred", ".valid?()", "L9"));
	CHECK(has_edge(rb, "lib_greeter_shop", "contains", "lib_greeter_shop_greeter"));
	CHECK(has_edge(rb, "lib_greeter_shop_greeter", "inherits", "base"));
	CHECK(has_edge(rb, "lib_greeter_shop_greeter_greet", "calls", "lib_util_util_clean", "EXTRACTED", "L6"));

	Extraction php = run_dir(fixture("php"));
	CHECK(has_node(php, "src_cart_cart", "Cart", "L6"));
	CHECK(has_node(php, "src_cart_make_cart", "make_cart()", "L27"));
	CHECK(has_edge(php, "src_cart_cart", "inherits", "basecart"));
	CHECK(has_edge(php, "src_cart_cart", "implements", "countable"));
	CHECK(has_edge(php, "src_cart", "imports", "app_models_item"));
	CHECK(has_edge(php, "src_cart_cart_add", "references", "app_models_item"));
	CHECK(has_edge(php, "src_cart_cart_add", "calls", "src_cart_cart_log", "EXTRACTED", "L13"));
	CHECK(has_edge(php, "src_cart_make_cart", "calls", "src_cart_cart"));
	const Node* stub = node(php, "app_models_item");
	CHECK(stub && stub->label == "App\\Models\\Item" && stub->source_file.empty());

	Extraction sh = run_dir(fixture("bash"));
	CHECK(has_node(sh, "build_sh__entry", "build.sh script", "L1"));
	CHECK(has_node(sh, "build_compile", "compile()", "L4"));
	CHECK(has_edge(sh, "build", "imports_from", "lib", "EXTRACTED", "L2"));
	CHECK(has_edge(sh, "build", "defines", "build_compile"));
	CHECK(has_edge(sh, "build_sh__entry", "calls", "build_main", "EXTRACTED", "L13"));
	CHECK(has_edge(sh, "build_main", "calls", "build_compile", "EXTRACTED", "L10"));
	CHECK(has_edge(sh, "build_compile", "calls", "lib_log", "EXTRACTED", "L5"));

	Extraction kt = run_dir(fixture("kotlin"));
	CHECK(has_node(kt, "main_item", "Item", "L9"));
	CHECK(has_node(kt, "main_item_discount", ".discount()", "L11"));
	CHECK(has_edge(kt, "main_item", "implements", "main_priced", "EXTRACTED", "L9"));
	CHECK(has_edge(kt, "main_item_price", "calls", "main_item_discount", "EXTRACTED", "L10"));
	CHECK(has_edge(kt, "main_priced_price", "dispatches_to", "main_item_price", "INFERRED"));
	CHECK(has_edge(kt, "main", "imports", "max"));
}

void test_detect(const fs::path& tmp) {
	std::error_code ec;
	fs::remove_all(tmp, ec);
	auto write = [&](const std::string& rel, const std::string& text) {
		fs::create_directories((tmp / rel).parent_path(), ec);
		std::ofstream(tmp / rel, std::ios::binary) << text;
	};
	write("a.py", "def f():\n    return 1\n");
	write("node_modules/x/index.js", "x\n");
	write("build/out.js", "x\n");
	write("gen/skip.py", "x = 1\n");
	write("gen/keep.py", "x = 1\n");
	write(".gitignore", "gen/*\n!gen/keep.py\n*.log\n");
	write("sub/.gitignore", "/local.py\n");
	write("sub/local.py", "x\n");
	write("sub/other.py", "x\n");
	write("debug.log", "x\n");
	write("docs/guide.md", "one two three\n");
	write("paper.pdf", "%PDF");
	write("img/logo.png", "png");
	write(".env", "SECRET=1\n");
	write("package-lock.json", "{}");
	write("venv2/pyvenv.cfg", "home = /usr\n");
	write("venv2/lib.py", "x\n");
	Corpus c = detect(tmp);
	std::set<std::string> code(c.code.begin(), c.code.end());
	CHECK(code.count("a.py"));
	CHECK(code.count("gen/keep.py"));
	CHECK(!code.count("gen/skip.py"));
	CHECK(!code.count("sub/local.py"));
	CHECK(code.count("sub/other.py"));
	CHECK(!code.count("node_modules/x/index.js"));
	CHECK(!code.count("build/out.js"));
	CHECK(!code.count("venv2/lib.py"));
	CHECK(!code.count("package-lock.json"));
	CHECK(c.documents.size() == 1 && c.documents[0] == "docs/guide.md");
	CHECK(c.papers.size() == 1);
	CHECK(c.images.size() == 1);
	CHECK(c.total_words > 0 && c.warning.find("fits in a single context window") != std::string::npos);
	// a scan of a subfolder honours the ancestors' rules, anchored where their ignore file sits
	write("repo/.git/HEAD", "ref\n");
	write("repo/.gitignore", "skills/\n!pkg/skills/\n*.tmp.py\n");
	write("repo/pkg/skills/s.py", "x\n");
	write("repo/pkg/other/skills/t.py", "x\n");
	write("repo/pkg/a.tmp.py", "x\n");
	write("repo/pkg/b.py", "x\n");
	Corpus sub = detect(tmp / "repo" / "pkg");
	std::set<std::string> subcode(sub.code.begin(), sub.code.end());
	CHECK(subcode.count("skills/s.py"));
	CHECK(!subcode.count("other/skills/t.py"));
	CHECK(!subcode.count("a.tmp.py"));
	CHECK(subcode.count("b.py"));
	DetectOptions only;
	only.include = [](const std::string& rel) { return rel.rfind("sub/", 0) == 0; };
	Corpus s = detect(tmp, only);
	CHECK(s.code.size() == 1 && s.code[0] == "sub/other.py");
	DetectOptions ex;
	ex.exclude = { "sub/" };
	Corpus e = detect(tmp, ex);
	CHECK(std::find(e.code.begin(), e.code.end(), "sub/other.py") == e.code.end());
	fs::remove_all(tmp, ec);
}

std::string signature(const Extraction& x) {
	std::string s;
	for (auto& n : x.nodes) s += n.id + "|" + n.label + "|" + n.source_location + "\n";
	for (auto& e : x.edges) s += e.source + ">" + e.relation + ">" + e.target + "|" + e.confidence + "|" + e.source_location + "\n";
	return s;
}

void test_deterministic() {
	fs::path root = fs::path(GRAPH_FIXTURES);
	Corpus c = detect(root);
	std::string a = signature(extract(root, c.code, 8));
	std::string b = signature(extract(root, c.code, 1));
	CHECK(a == b);
	CHECK(!a.empty());
}

// graphify's worked example (its repository's worked/httpx/raw), when its sources are checked out
void test_httpx_parity() {
	const char* env = std::getenv("GRAPHIFY_SRC");
	fs::path root = fs::path(env ? env : "/tmp/gfy/src") / "worked/httpx/raw";
	std::error_code ec;
	if (!fs::exists(root, ec)) {
		std::printf("  httpx parity: skipped (no graphify checkout at %s)\n", root.string().c_str());
		return;
	}
	Extraction x = run_dir(root);
	std::map<std::string, int> rels;
	size_t code = 0, rationale = 0;
	for (auto& e : x.edges) rels[e.relation]++;
	for (auto& n : x.nodes) (n.file_type == "rationale" ? rationale : code)++;
	std::printf("  httpx: %zu code + %zu rationale nodes, %zu edges (graphify 0.9: 145 + 50 nodes, 395 edges)\n", code,
		rationale, x.edges.size());
	for (auto& [r, n] : rels) std::printf("    %-14s %d\n", r.c_str(), n);
	// the structure is graphify's exactly
	CHECK(rels["contains"] == 50);
	CHECK(rels["method"] == 88);
	CHECK(rels["inherits"] == 30);
	CHECK(rationale == 50);
	CHECK(rels["rationale_for"] == 50);
	CHECK(rels["imports_from"] == 10);
	CHECK(rels["calls"] >= 40);
	CHECK(rels["uses"] >= 25);
}

void test_speed() {
	const char* env = std::getenv("GRAPHIFY_SRC");
	fs::path root = fs::path(env ? env : "/tmp/gfy/src") / "graphify";
	std::error_code ec;
	if (!fs::exists(root, ec)) return;
	auto t0 = std::chrono::steady_clock::now();
	Corpus c = detect(root);
	Extraction x = extract(root, c.code);
	double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("  speed: graphify's own sources, %zu files -> %zu nodes, %zu edges in %.2fs\n", c.code.size(), x.nodes.size(),
		x.edges.size(), s);
	CHECK(s < 30.0);
}

int dump(const char* folder, const char* out) {
	Extraction x = run_dir(folder);
	std::string j = "{\"nodes\": [";
	auto q = [](const std::string& s) {
		std::string r = "\"";
		for (char c : s) {
			if (c == '"' || c == '\\') r += '\\';
			if (c == '\n') { r += "\\n"; continue; }
			r += c;
		}
		return r + "\"";
	};
	for (size_t i = 0; i < x.nodes.size(); ++i) {
		auto& n = x.nodes[i];
		j += (i ? ",\n" : "\n") + std::string("{\"id\": ") + q(n.id) + ", \"label\": " + q(n.label) + ", \"file_type\": " + q(n.file_type) +
			", \"source_file\": " + q(n.source_file) + ", \"source_location\": " + q(n.source_location) + ", \"kind\": " + q(n.kind) + "}";
	}
	j += "], \"edges\": [";
	for (size_t i = 0; i < x.edges.size(); ++i) {
		auto& e = x.edges[i];
		j += (i ? ",\n" : "\n") + std::string("{\"source\": ") + q(e.source) + ", \"target\": " + q(e.target) + ", \"relation\": " +
			q(e.relation) + ", \"confidence\": " + q(e.confidence) + ", \"source_file\": " + q(e.source_file) +
			", \"source_location\": " + q(e.source_location) + ", \"context\": " + q(e.context) + "}";
	}
	j += "]}\n";
	std::ofstream(out, std::ios::binary) << j;
	std::printf("%zu %zu\n", x.nodes.size(), x.edges.size());
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	if (argc == 4 && std::strcmp(argv[1], "--dump") == 0) return dump(argv[2], argv[3]);
	test_ids();
	test_python();
	test_js_ts();
	test_go();
	test_c_cpp();
	test_cpp_refs();
	test_other_languages();
	test_detect(fs::temp_directory_path() / "odin_graph_detect_test");
	test_deterministic();
	test_httpx_parity();
	test_speed();
	std::printf("unit_graph_extract: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
