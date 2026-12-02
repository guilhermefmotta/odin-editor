// The embedded browser's pure side (src/browser): WebSocket framing and handshake, the DevTools
// protocol's ids / replies / events, finding the browser's DevTools URL, the picker's selectors,
// source candidates of Angular / React / Vue / Svelte payloads, template lines, source maps,
// console entries, link routing; and, when a Chrome / Edge / Chromium is installed, the whole
// picker pipeline against a static page served by python3 (with an Angular-like `ng` global):
// headless browser, inspect mode, a click, the element's report, its source in a workspace.
#include "browser/cdp.hpp"
#include "browser/chrome.hpp"
#include "browser/inspect.hpp"
#include "browser/links.hpp"
#include "browser/picker.hpp"
#include "browser/resolver.hpp"
#include "browser/websocket.hpp"
#include "core/files.hpp"
#include "core/process.hpp"
#include "features/text_search.hpp"
#include "remote/net.hpp"
#include "workspace/file_index.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <thread>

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
using namespace ed;
using namespace ed::browser;

std::string hex(std::string_view bytes) {
	static const char* digits = "0123456789abcdef";
	std::string out;
	for (unsigned char c : bytes) {
		out.push_back(digits[c >> 4]);
		out.push_back(digits[c & 15]);
	}
	return out;
}

void write(const fs::path& file, const std::string& text) {
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	std::ofstream(file, std::ios::binary) << text;
}

// ---------------------------------------------------------------------------

void test_websocket() {
	CHECK(hex(ws::sha1("abc")) == "a9993e364706816aba3e25717850c26c9cd0d89d");
	CHECK(hex(ws::sha1("")) == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
	// RFC 6455's example
	CHECK(ws::accept_key("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

	// a masked client frame: header, mask, payload xored
	const std::string f = ws::encode_frame(ws::Opcode::Text, "Hi", true, 0x01020304u);
	CHECK(f.size() == 2 + 4 + 2);
	CHECK(static_cast<unsigned char>(f[0]) == 0x81 && static_cast<unsigned char>(f[1]) == (0x80 | 2));
	CHECK(f[6] == ('H' ^ 0x01) && f[7] == ('i' ^ 0x02));
	// lengths: 7-bit, 16-bit, 64-bit
	CHECK(static_cast<unsigned char>(ws::encode_frame(ws::Opcode::Binary, std::string(126, 'x'), false, 0)[1]) == 126);
	CHECK(static_cast<unsigned char>(ws::encode_frame(ws::Opcode::Binary, std::string(70000, 'x'), false, 0)[1]) == 127);

	// the parser: masked frames back to messages, a fragmented one with a ping in its middle, bytes one at a time
	ws::FrameParser parser;
	std::string wire = ws::encode_frame(ws::Opcode::Text, "first", true, 0xA1B2C3D4u);
	wire += ws::encode_frame(ws::Opcode::Text, "par", false, 0, false);
	wire += ws::encode_frame(ws::Opcode::Ping, "p", false, 0);
	wire += ws::encode_frame(ws::Opcode::Continuation, std::string(70000, 'y'), false, 0, false);
	wire += ws::encode_frame(ws::Opcode::Continuation, "end", false, 0, true);
	std::vector<ws::FrameParser::Message> got;
	for (char c : wire) {
		parser.feed(std::string_view(&c, 1));
		ws::FrameParser::Message m;
		while (parser.next(m)) got.push_back(m);
	}
	CHECK(!parser.failed());
	CHECK(got.size() == 3);
	CHECK(got.size() == 3 && got[0].payload == "first" && got[0].opcode == ws::Opcode::Text);
	CHECK(got.size() == 3 && got[1].opcode == ws::Opcode::Ping && got[1].payload == "p");
	CHECK(got.size() == 3 && got[2].payload.size() == 3 + 70000 + 3 && got[2].payload.starts_with("pary") && got[2].payload.ends_with("yend"));
	// a continuation without a start is an error
	ws::FrameParser bad;
	bad.feed(ws::encode_frame(ws::Opcode::Continuation, "x", false, 0));
	ws::FrameParser::Message m;
	CHECK(!bad.next(m) && bad.failed());

	// URLs and the handshake
	auto url = ws::parse_url("ws://127.0.0.1:9222/devtools/browser/abc-123");
	CHECK(url && url->host == "127.0.0.1" && url->port == 9222 && url->path == "/devtools/browser/abc-123");
	CHECK(!ws::parse_url("http://x/"));
	auto v6 = ws::parse_url("ws://[::1]:9000/x");
	CHECK(v6 && v6->host == "::1" && v6->port == 9000);
	const std::string req = ws::handshake_request(*url, "dGhlIHNhbXBsZSBub25jZQ==");
	CHECK(req.starts_with("GET /devtools/browser/abc-123 HTTP/1.1\r\n") && req.find("Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==") != std::string::npos);
	std::string error;
	CHECK(ws::check_handshake("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n",
		"dGhlIHNhbXBsZSBub25jZQ==", error));
	CHECK(!ws::check_handshake("HTTP/1.1 403 Forbidden\r\n", "x", error) && error.find("403") != std::string::npos);
	CHECK(!ws::check_handshake("HTTP/1.1 101 OK\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: nope\r\n", "dGhlIHNhbXBsZSBub25jZQ==", error));
}

void test_cdp() {
	CdpDispatcher d;
	int id1 = 0, id2 = 0;
	Json got_result;
	std::string got_error = "unset";
	const std::string line = d.request("Page.navigate", Json::object({ { "url", "http://x" } }), "S1",
		[&](const Json& r, const std::string& e) {
			got_result = r;
			got_error = e;
		},
		&id1);
	auto parsed = Json::parse(line);
	CHECK(parsed && (*parsed)["method"].as_string() == "Page.navigate" && (*parsed)["sessionId"].as_string() == "S1" && (*parsed)["id"].as_int() == id1);
	std::string second_error;
	d.request("Runtime.evaluate", Json::object(), "", [&](const Json&, const std::string& e) { second_error = e; }, &id2);
	CHECK(id2 == id1 + 1);
	CHECK(d.pending() == 2);
	// an event, then the replies out of order
	std::string event_method, event_session;
	d.set_event_handler([&](const std::string& method, const Json& params, const std::string& session) {
		event_method = method;
		event_session = session;
		CHECK(params["frameId"].as_string() == "F");
	});
	d.handle(R"({"method":"Page.frameNavigated","params":{"frameId":"F"},"sessionId":"S1"})");
	CHECK(event_method == "Page.frameNavigated" && event_session == "S1");
	d.handle(std::format(R"({{"id":{},"error":{{"code":-32000,"message":"Cannot find context"}}}})", id2));
	CHECK(second_error == "Cannot find context");
	d.handle(std::format(R"({{"id":{},"result":{{"frameId":"F","loaderId":"L"}}}})", id1));
	CHECK(got_error.empty() && got_result["loaderId"].as_string() == "L");
	CHECK(d.pending() == 0);
	d.handle(R"({"id":999,"result":{}})"); // an unknown id: ignored
	d.handle("not json");
	std::string failed;
	d.request("X.y", Json::object(), "", [&](const Json&, const std::string& e) { failed = e; });
	d.fail_all("gone");
	CHECK(failed == "gone" && d.pending() == 0);
}

void test_chrome_output() {
	CHECK(devtools_url_from_output("\nDevTools listening on ws://127.0.0.1:53211/devtools/browser/0f3c-11\n") == "ws://127.0.0.1:53211/devtools/browser/0f3c-11");
	CHECK(devtools_url_from_output("DevTools listening on ws://127.0.0.1:532") == ""); // the line is not whole yet
	CHECK(devtools_url_from_output("[1201/101010.1:ERROR:x] something else\n") == "");
	CHECK(devtools_url_from_port_file("53211\n/devtools/browser/abc\n") == "ws://127.0.0.1:53211/devtools/browser/abc");
	CHECK(devtools_url_from_port_file("garbage") == "");
	const auto args = chrome_args("/x/chrome", "/tmp/profile");
	bool headless = false, profile = false, port = false;
	for (const auto& a : args) {
		headless = headless || a.starts_with("--headless");
		profile = profile || a == "--user-data-dir=/tmp/profile";
		port = port || a == "--remote-debugging-port=0";
	}
	CHECK(headless && profile && port && args.front() == "/x/chrome");
	CHECK(!chrome_locations().empty());
}

NodeStep step(std::string tag, std::string id = {}, std::vector<std::string> classes = {}, int nth = 1, int same = 1) {
	NodeStep s;
	s.tag = std::move(tag);
	s.id = std::move(id);
	s.classes = std::move(classes);
	s.nth = nth;
	s.same = same;
	return s;
}

void test_selectors() {
	CHECK(generated_class("ng-star-inserted") && generated_class("css-1x2y3z") && generated_class("title__x1Y2z") && generated_class("md:flex") &&
		  generated_class("item-12345") && !generated_class("title") && !generated_class("btn-primary") && !generated_class("header_title"));
	CHECK(generated_id(":r1:") && generated_id("mat-input-3") && generated_id("12") && generated_id("ember123") && !generated_id("save") && !generated_id("main-nav"));

	// a unique, stable id wins
	std::vector<NodeStep> chain = { step("button", "save", { "btn" }), step("div"), step("body"), step("html") };
	chain[0].id_unique = true;
	CHECK(build_selector(chain) == "#save");
	// a test id
	chain = { step("button", "", { "btn" }), step("div"), step("body"), step("html") };
	chain[0].attrs = { { "data-testid", "submit" } };
	chain[0].testid_unique = true;
	CHECK(build_selector(chain) == "[data-testid=\"submit\"]");
	// a path up to the custom element host, generated classes left out, nth-of-type where siblings share the tag
	chain = { step("h1", "", { "title", "ng-star-inserted" }), step("div", "", { "header" }, 2, 3), step("app-orders", "", {}, 1, 1), step("main"), step("body"),
		step("html") };
	CHECK(build_selector(chain) == "app-orders > div.header:nth-of-type(2) > h1.title");
	CHECK(full_path_selector(chain) == "body > main > app-orders > div:nth-of-type(2) > h1");
	// an ancestor's unique id anchors the path; a generated id does not
	chain = { step("li", "", {}, 3, 5), step("ul", "menu"), step("body"), step("html") };
	chain[1].id_unique = true;
	CHECK(build_selector(chain) == "#menu > li:nth-of-type(3)");
	chain[1].id = ":r5:";
	CHECK(build_selector(chain) == "body > ul > li:nth-of-type(3)");
	// escaping
	chain = { step("div", "", { "2col", "a.b" }), step("body") };
	CHECK(build_selector(chain) == "body > div.\\32 col.a\\.b");
	CHECK(element_label(step("h1", "", { "ng-x", "title" })) == "<h1.title>");
	CHECK(element_label(step("button", "save")) == "<button#save>");
}

PickedElement element_with(std::vector<FrameworkInfo> frameworks) {
	PickedElement e;
	e.url = "http://localhost:4200/orders";
	e.chain = { step("h1", "", { "title" }), step("div", "", { "header" }), step("app-orders"), step("body"), step("html") };
	e.text = "Orders";
	e.frameworks = std::move(frameworks);
	return e;
}

void test_payloads() {
	// the helper's JSON shape, as the page returns it
	const auto json = Json::parse(R"({"url":"http://localhost:4200/","title":"App",
		"chain":[{"tag":"H1","id":"","classes":["title","ng-star-inserted"],"attrs":{"data-testid":"heading"},"nth":1,"same":1,"testid_unique":true},
		         {"tag":"app-orders","id":"","classes":[],"attrs":{},"nth":1,"same":1}],
		"text":"Orders","html":"<h1 class=\"title\">Orders</h1>","styles":{"font-size":"24px","font-weight":"600"},
		"rect":{"x":10,"y":20,"width":300,"height":40},"scrollX":0,"scrollY":100,"dpr":2,
		"frameworks":[{"framework":"angular","component":"OrdersComponent","selector":"app-orders","owner":true,"inputs":{"title":"\"Orders\""}}]})");
	CHECK(json.has_value());
	auto e = parse_element(*json);
	CHECK(e && e->chain.size() == 2 && e->chain[0].tag == "h1" && e->chain[0].attrs.size() == 1 && e->chain[0].testid_unique);
	CHECK(e && e->styles.size() == 2 && e->rect.width == 300 && e->scroll_y == 100 && e->device_pixel_ratio == 2);
	CHECK(e && e->frameworks.size() == 1 && e->frameworks[0].selector == "app-orders" && e->frameworks[0].inputs.size() == 1);
	CHECK(e && build_selector(e->chain) == "[data-testid=\"heading\"]");
	CHECK(!parse_element(*Json::parse(R"({"chain":[]})")));

	CHECK(normalize_source_path("webpack://my-app/./src/app/x.component.ts") == "src/app/x.component.ts");
	CHECK(normalize_source_path("webpack:///./src/App.jsx") == "src/App.jsx");
	CHECK(normalize_source_path("http://localhost:5173/src/App.tsx?t=1700000000") == "src/App.tsx");
	CHECK(normalize_source_path("/@fs/home/me/proj/src/App.vue") == "/home/me/proj/src/App.vue");
	CHECK(normalize_source_path("file:///C:/proj/src/a.ts") == "C:/proj/src/a.ts");
	CHECK(normalize_source_path("/src/lib/Card.svelte") == "src/lib/Card.svelte");
	CHECK(normalize_source_path("/home/me/proj/src/App.tsx") == "/home/me/proj/src/App.tsx");

	// React up to 18: _debugSource
	FrameworkInfo react;
	react.framework = "react";
	react.component = "OrdersPage";
	react.file = "/home/me/shop/src/pages/Orders.tsx";
	react.line = 42;
	react.column = 7;
	auto c = source_candidates(element_with({ react }));
	CHECK(c.size() == 1 && c[0].file == "/home/me/shop/src/pages/Orders.tsx" && c[0].line == 42 && c[0].confidence > 0.9);
	// React 19: the creation stack (the runtime's frames skipped)
	FrameworkInfo react19;
	react19.framework = "react";
	react19.component = "App";
	react19.stack = "Error: react-stack-top-frame\n    at exports.jsxDEV (http://localhost:5173/node_modules/.vite/deps/react_jsx-dev-runtime.js?v=1:250:30)\n"
					"    at App (http://localhost:5173/src/App.tsx?t=1712:31:9)\n    at renderWithHooks (http://localhost:5173/node_modules/.vite/deps/chunk-X.js:1:2)";
	c = source_candidates(element_with({ react19 }));
	CHECK(c.size() == 1 && c[0].file == "src/App.tsx" && c[0].line == 31 && c[0].column == 9 && c[0].component == "App");
	// Vue: the component's file, no line
	FrameworkInfo vue;
	vue.framework = "vue";
	vue.component = "OrderList";
	vue.file = "/home/me/shop/src/components/OrderList.vue";
	vue.owner = true;
	c = source_candidates(element_with({ vue }));
	CHECK(c.size() == 1 && c[0].line == 0 && c[0].why.find("Vue") != std::string::npos);
	// Svelte
	FrameworkInfo svelte;
	svelte.framework = "svelte";
	svelte.file = "src/routes/+page.svelte";
	svelte.line = 12;
	c = source_candidates(element_with({ svelte }));
	CHECK(c.size() == 1 && c[0].file == "src/routes/+page.svelte" && c[0].line == 12);
	// Angular: a component to find (by selector), the element's own and its owner
	FrameworkInfo ng;
	ng.framework = "angular";
	ng.component = "OrdersComponent";
	ng.selector = "app-orders";
	ng.owner = true;
	FrameworkInfo attr;
	attr.framework = "attribute";
	attr.file = "src/app/orders/orders.component.html";
	attr.line = 3;
	c = source_candidates(element_with({ ng, attr }));
	CHECK(c.size() == 2 && c[0].framework == "attribute" && c[1].framework == "angular" && c[1].selector == "app-orders" && c[1].file.empty());
}

void test_templates() {
	const std::string html = "<div class=\"header\">\n  <h1>Other</h1>\n  <h1\n     class=\"title big\">\n    Orders\n  </h1>\n</div>\n";
	PickedElement e = element_with({});
	e.chain[0].classes = { "title", "big" };
	CHECK(locate_in_template(html, e) == 3);
	// the text alone, when no tag matches
	e.chain[0].tag = "span";
	CHECK(locate_in_template(html, e) == 5);
	// an inline template, the tag after it
	const std::string ts = "@Component({\n  selector: 'app-x',\n  template: `\n    <h1 class=\"title\">Orders</h1>\n  `,\n  styleUrls: ['./x.css', './y.scss']\n})\nexport class X {}\n";
	e.chain[0].tag = "h1";
	CHECK(inline_template_line(ts) == 3);
	CHECK(locate_in_template(ts, e, 3) == 4);
	CHECK(template_url_of("@Component({ selector: 'app-orders', templateUrl: './orders.component.html' })") == "./orders.component.html");
	CHECK(template_url_of(ts).empty());
	const auto styles = style_urls_of(ts);
	CHECK(styles.size() == 2 && styles[0] == "./x.css" && styles[1] == "./y.scss");
	CHECK(style_urls_of("styleUrl: './a.css'").size() == 1);
}

void test_source_maps() {
	// line 1 -> a.ts line 1; line 2 col 0 -> a.ts line 2; col 4 -> b.ts line 10 col 2
	const auto map = SourceMap::parse(R"({"version":3,"sources":["a.ts","b.ts"],"sourceRoot":"","mappings":"AAAA;AACA,ICQE"})");
	CHECK(map.has_value());
	if (map) {
		auto p = map->lookup(1, 0);
		CHECK(p && p->source == "a.ts" && p->line == 1);
		p = map->lookup(2, 0);
		CHECK(p && p->source == "a.ts" && p->line == 2);
		p = map->lookup(2, 6);
		CHECK(p && p->source == "b.ts" && p->line == 10 && p->column == 2);
		CHECK(!map->lookup(9, 0));
	}
	CHECK(!SourceMap::parse("{}"));
	CHECK(source_map_url("var a=1;\n//# sourceMappingURL=main.js.map\n") == "main.js.map");
	CHECK(source_map_url("x") == "");
	CHECK(resolve_url("http://localhost:4200/main.js?v=1", "main.js.map") == "http://localhost:4200/main.js.map");
	CHECK(resolve_url("http://localhost:4200/a/b/c.js", "../d.js.map") == "http://localhost:4200/a/d.js.map");
	CHECK(resolve_url("http://localhost:4200/a/c.js", "/x.map") == "http://localhost:4200/x.map");
	CHECK(resolve_url("http://h/a.js", "data:application/json;base64,e30=").starts_with("data:"));
}

void test_console() {
	auto log = console_entry("Runtime.consoleAPICalled", *Json::parse(R"J({"type":"error","args":[{"type":"string","value":"boom"},{"type":"number","value":3}],
		"stackTrace":{"callFrames":[{"functionName":"load","url":"http://localhost:4200/main.js","lineNumber":9,"columnNumber":4}]}})J"));
	CHECK(log && log->level == "error" && log->text == "boom 3" && log->line == 10 && log->column == 5 && log->stack.find("at load") != std::string::npos);
	auto ex = console_entry("Runtime.exceptionThrown", *Json::parse(R"J({"exceptionDetails":{"text":"Uncaught","lineNumber":0,"columnNumber":10,"url":"http://h/x.js",
		"exception":{"description":"TypeError: x is undefined\n    at f (http://h/x.js:1:11)"}}})J"));
	CHECK(ex && ex->level == "exception" && ex->text == "TypeError: x is undefined" && ex->stack.find("at f") != std::string::npos);
	auto net = console_entry("Log.entryAdded", *Json::parse(R"J({"entry":{"source":"network","level":"error","text":"Failed to load resource: 404","url":"http://h/api"}})J"));
	CHECK(net && net->level == "network");
	CHECK(!console_entry("Page.loadEventFired", Json::object()));
	ConsoleEntry mapped = *log;
	mapped.source = "src/app/orders/orders.component.ts:12:5";
	NetworkFailure f{ "GET", "http://localhost:4200/api/orders", "404 Not Found", 404, "Fetch", 0, 0 };
	const std::string md = errors_markdown({ mapped }, { f }, "http://localhost:4200/");
	CHECK(md.find("boom 3") != std::string::npos && md.find("src/app/orders/orders.component.ts:12:5") != std::string::npos);
	CHECK(md.find("GET http://localhost:4200/api/orders → 404 Not Found (Fetch)") != std::string::npos);
}

void test_links() {
	CHECK(is_local_url("http://localhost:4200/x") && is_local_url("http://127.0.0.1:8080") && is_local_url("https://app.localhost") &&
		  is_local_url("http://[::1]:3000/") && !is_local_url("https://example.com") && !is_local_url("file:///x"));
	CHECK(route_link("http://localhost:4200", LinkMode::Auto, false) == LinkTarget::Internal);
	CHECK(route_link("http://localhost:4200", LinkMode::Auto, true) == LinkTarget::External);
	CHECK(route_link("https://example.com", LinkMode::Auto, false) == LinkTarget::External);
	CHECK(route_link("https://example.com", LinkMode::Auto, true) == LinkTarget::Internal);
	CHECK(route_link("https://example.com", LinkMode::Internal, false) == LinkTarget::Internal);
	CHECK(route_link("http://localhost:1", LinkMode::External, false) == LinkTarget::External);
	CHECK(route_link("mailto:a@b.c", LinkMode::Internal, true) == LinkTarget::External);
	CHECK(link_mode_from("internal") == LinkMode::Internal && std::string(link_mode_name(LinkMode::External)) == "external");

	CHECK(dev_server_url("  ➜  Local:   http://localhost:5173/") == "http://localhost:5173/");
	CHECK(dev_server_url("** Angular Live Development Server is listening on localhost:4200, open your browser on http://localhost:4200/ **") == "http://localhost:4200/");
	CHECK(dev_server_url("  Local:        http://localhost:3000") == "http://localhost:3000");
	CHECK(dev_server_url("Tomcat started on port 8080 (http) with context path ''") == "http://localhost:8080");
	CHECK(dev_server_url("Tomcat started on port(s): 8081 (http)") == "http://localhost:8081");
	CHECK(dev_server_url("Serving at http://0.0.0.0:8000/.") == "http://localhost:8000/");
	CHECK(dev_server_url("Compiled successfully.") == "");
	CHECK(dev_server_url("  ➜  Network: http://192.168.1.4:5173/") == "");

	CHECK(rewrite_forwarded("http://localhost:4200/orders?x=1", { { 4200, 51234 } }) == "http://localhost:51234/orders?x=1");
	CHECK(rewrite_forwarded("http://localhost:3000/", { { 4200, 51234 } }) == "http://localhost:3000/");
	CHECK(rewrite_forwarded("https://example.com:4200/", { { 4200, 1 } }) == "https://example.com:4200/");
	CHECK(local_port("http://localhost:4200/") == 4200 && local_port("http://localhost/") == 80 && local_port("https://x.io") == 0);

	CHECK(normalize_typed_url("localhost:4200") == "http://localhost:4200");
	CHECK(normalize_typed_url(":8080/x") == "http://localhost:8080/x");
	CHECK(normalize_typed_url("example.com/docs") == "https://example.com/docs");
	CHECK(normalize_typed_url("http://a.b") == "http://a.b");
	CHECK(normalize_typed_url("angular signals") == "https://duckduckgo.com/?q=angular+signals");
	const std::vector<std::string> history = { "http://localhost:4200/orders", "https://www.example.com/", "http://localhost:3000/" };
	auto completed = complete_url(history, "local");
	CHECK(completed.size() == 2 && completed[0] == "http://localhost:4200/orders");
	completed = complete_url(history, "exa");
	CHECK(completed.size() == 1 && completed[0] == "https://www.example.com/");
	completed = complete_url(history, "orders");
	CHECK(completed.size() == 1);

	bool called = false;
	CHECK(!open_link("http://x", false));
	set_link_handler([&](const std::string&, bool) { return called = true; });
	CHECK(open_link("http://x", false) && called);
	set_link_handler(nullptr);
}

void test_markdown() {
	PickedElement e = element_with({});
	e.selector = "app-orders > div.header > h1.title";
	e.styles = { { "font-size", "24px" } };
	e.rect = { 10, 20, 300, 40 };
	e.outer_html = "<h1 class=\"title\">Orders</h1>";
	FrameworkInfo ng;
	ng.framework = "angular";
	ng.component = "OrdersComponent";
	ng.inputs = { { "title", "\"Orders\"" } };
	e.frameworks = { ng };
	SourceCandidate t;
	t.framework = "angular";
	t.component = "OrdersComponent";
	t.file = "/work/shop/src/app/orders/orders.component.html";
	t.line = 12;
	t.resolved = true;
	t.confidence = 0.9;
	t.why = "Angular component OrdersComponent (template)";
	CHECK(chip_label(e, { t }) == "<h1.title> \xC2\xB7 orders.component.html:12");
	CHECK(chip_label(e, {}) == "<h1.title>");
	const std::string md = context_markdown(e, { t }, "/work/shop");
	CHECK(md.find("`src/app/orders/orders.component.html:12`") != std::string::npos);
	CHECK(md.find("Selector: `app-orders > div.header > h1.title`") != std::string::npos);
	CHECK(md.find("font-size: 24px") != std::string::npos && md.find("Inputs of OrdersComponent: title = \"Orders\"") != std::string::npos);
	CHECK(md.find("```html\n<h1 class=\"title\">Orders</h1>") != std::string::npos);
}

// a workspace in memory: search is a plain / regex match per line
WorkspaceIo memory_io(std::map<std::string, std::string> files) {
	auto shared = std::make_shared<std::map<std::string, std::string>>(std::move(files));
	WorkspaceIo io;
	io.read = [shared](const std::string& path, std::function<void(std::optional<std::string>)> done) {
		const auto it = shared->find(path);
		done(it == shared->end() ? std::nullopt : std::optional<std::string>(it->second));
	};
	io.search = [shared](const std::string& root, const std::string& query, bool regex, const std::string& include, std::function<void(std::vector<WorkspaceHit>)> done) {
		std::vector<WorkspaceHit> hits;
		Matcher matcher(query, SearchOptions{ true, false, regex });
		GlobList globs(include);
		for (const auto& [path, text] : *shared) {
			if (!path.starts_with(root + "/")) continue;
			const std::string rel = path.substr(root.size() + 1);
			if (!globs.empty() && !globs.matches(rel)) continue;
			for (const auto& h : text_search::search(text, matcher)) hits.push_back({ path, h.line + 1, h.preview });
		}
		done(std::move(hits));
	};
	return io;
}

void test_resolver() {
	CHECK(join_relative("/w/src/app/orders", "./orders.component.html") == "/w/src/app/orders/orders.component.html");
	CHECK(join_relative("/w/src/app/orders", "../shared/x.css") == "/w/src/app/shared/x.css");
	CHECK(join_relative("ssh://host/home/me/w", "src/a.ts") == "ssh://host/home/me/w/src/a.ts");
	CHECK(parent_dir("/w/a/b.ts") == "/w/a");

	const std::map<std::string, std::string> files = {
		{ "/w/src/app/orders/orders.component.ts",
			"import { Component, Input } from '@angular/core';\n\n@Component({\n  selector: 'app-orders',\n  templateUrl: './orders.component.html',\n  styleUrls: ['./orders.component.css'],\n})\nexport class OrdersComponent {\n  @Input() title = 'Orders';\n}\n" },
		{ "/w/src/app/orders/orders.component.html", "<div class=\"header\">\n  <h1 class=\"title\">{{ title }}</h1>\n</div>\n" },
		{ "/w/src/app/orders/orders.component.css", "h1 { color: red; }\n" },
		{ "/w/src/pages/Orders.tsx", "export function Orders() {\n  return (\n    <div>\n      <h1 className=\"title\">Orders</h1>\n    </div>\n  );\n}\n" },
		{ "/w/src/static/about.html", "<main>\n  <p class=\"lead\">Read more about us</p>\n</main>\n" },
	};
	// Angular: by selector -> class, template (with the element's line), styles
	FrameworkInfo ng;
	ng.framework = "angular";
	ng.component = "OrdersComponent";
	ng.selector = "app-orders";
	ng.owner = true;
	PickedElement e = element_with({ ng });
	std::vector<SourceCandidate> out;
	resolve_sources(e, source_candidates(e), { "/w" }, memory_io(files), [&](std::vector<SourceCandidate> r) { out = std::move(r); });
	CHECK(out.size() == 3);
	CHECK(!out.empty() && out[0].file == "/w/src/app/orders/orders.component.html" && out[0].line == 2 && out[0].resolved && out[0].confidence >= 0.9);
	CHECK(out.size() >= 2 && out[1].file == "/w/src/app/orders/orders.component.ts" && out[1].line == 4);
	CHECK(out.size() >= 3 && out[2].file == "/w/src/app/orders/orders.component.css");
	// a production build: only the host's tag; the class name read from the file
	ng.component.clear();
	e = element_with({ ng });
	resolve_sources(e, source_candidates(e), { "/w" }, memory_io(files), [&](std::vector<SourceCandidate> r) { out = std::move(r); });
	CHECK(!out.empty() && out[0].line == 2 && out[0].component == "OrdersComponent");
	// a path of the dev server (relative), found under the root; one from another machine, by its tail
	FrameworkInfo react;
	react.framework = "react";
	react.file = "/app/src/pages/Orders.tsx"; // a container's path
	react.line = 4;
	e = element_with({ react });
	resolve_sources(e, source_candidates(e), { "/w" }, memory_io(files), [&](std::vector<SourceCandidate> r) { out = std::move(r); });
	CHECK(!out.empty() && out[0].file == "/w/src/pages/Orders.tsx" && out[0].line == 4 && out[0].resolved);
	// nothing from a framework: the text in the templates, then the class
	PickedElement plain = element_with({});
	plain.chain = { step("p", "", { "lead" }), step("main"), step("body") };
	plain.text = "Read more about us";
	resolve_sources(plain, source_candidates(plain), { "/w" }, memory_io(files), [&](std::vector<SourceCandidate> r) { out = std::move(r); });
	CHECK(out.size() == 1 && out[0].file == "/w/src/static/about.html" && out[0].line == 2 && out[0].framework == "text");
	plain.text = "nowhere";
	resolve_sources(plain, source_candidates(plain), { "/w" }, memory_io(files), [&](std::vector<SourceCandidate> r) { out = std::move(r); });
	CHECK(out.size() == 1 && out[0].framework == "class" && out[0].line == 2);
}

// ---------------------------------------------------------------------------
//  End to end: a real headless browser
// ---------------------------------------------------------------------------

int free_port() {
	net::Listener l;
	std::string error;
	if (!l.start(0, [](net::socket_t s) { net::close_socket(s); }, error)) return 0;
	const int port = l.port();
	l.stop();
	return port;
}

void test_end_to_end(const fs::path& dir) {
	const auto chrome = find_chrome();
	if (!chrome) {
		std::printf("end to end: no Chrome / Edge / Chromium found, skipped\n");
		return;
	}
	if (Process::which("python3").empty()) {
		std::printf("end to end: no python3, skipped\n");
		return;
	}
	const fs::path www = dir / "www", work = dir / "workspace";
	write(work / "src/app/orders/orders.component.ts",
		"import { Component } from '@angular/core';\n\n@Component({\n  selector: 'app-orders',\n  templateUrl: './orders.component.html',\n  styleUrls: ['./orders.component.css'],\n})\nexport class OrdersComponent {\n  title = 'Orders';\n}\n");
	write(work / "src/app/orders/orders.component.html", "<section class=\"page\">\n  <div class=\"header\">\n    <h1 class=\"title\">{{ title }}</h1>\n  </div>\n</section>\n");
	write(work / "src/app/orders/orders.component.css", ".title { font-size: 24px; }\n");
	// the page: what an Angular dev build renders, and an `ng` global like Angular's dev mode one
	write(www / "index.html", R"(<!doctype html><html><head><meta charset="utf-8"><title>Shop</title>
<style>body{margin:0;font-family:sans-serif}.title{font-size:24px;font-weight:600;margin:20px}</style></head>
<body><app-orders _nghost-ng-c1><section _ngcontent-ng-c1 class="page"><div _ngcontent-ng-c1 class="header">
<h1 _ngcontent-ng-c1 class="title ng-star-inserted">Orders</h1></div></section></app-orders>
<script>
class OrdersComponent { constructor() { this.title = 'Orders'; } }
OrdersComponent.ɵcmp = { selectors: [['app-orders']], inputs: { title: 'title' } };
const instance = new OrdersComponent();
window.ng = {
  getComponent: (el) => el.tagName === 'APP-ORDERS' ? instance : null,
  getOwningComponent: (el) => el.closest('app-orders') ? instance : null,
};
console.error('fixture error', 42);
</script></body></html>)");

	const int port = free_port();
	CHECK(port > 0);
	auto server = Process::spawn_tree({ "python3", "-m", "http.server", std::to_string(port), "--bind", "127.0.0.1" }, www, [](std::string_view) {}, [](int) {});
	CHECK(server != nullptr);
	if (!server) return;
	// the server answers
	for (int i = 0; i < 100; ++i) {
		std::string error;
		const net::socket_t s = net::connect_tcp("127.0.0.1", port, error);
		if (s != net::invalid_socket()) {
			net::close_socket(s);
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	ChromeProcess browser;
	std::string error;
	const std::string ws_url = browser.start(*chrome, dir / "browser-profile", error);
	CHECK(!ws_url.empty());
	if (ws_url.empty()) {
		std::fprintf(stderr, "chrome: %s\n", error.c_str());
		server->terminate();
		return;
	}
	auto cdp = std::make_shared<CdpClient>();
	CHECK(cdp->connect(ws_url, error));

	// the events the test waits for
	std::mutex mutex;
	std::condition_variable cv;
	bool loaded = false;
	int backend_node = 0;
	std::vector<ConsoleEntry> console;
	cdp->on_event([&](const std::string& method, const Json& params, const std::string&) {
		std::lock_guard lock(mutex);
		if (method == "Page.loadEventFired") loaded = true;
		else if (method == "Overlay.inspectNodeRequested") backend_node = params["backendNodeId"].as_int();
		else if (auto entry = console_entry(method, params)) console.push_back(*entry);
		cv.notify_all();
	});
	auto wait_for = [&](auto predicate) {
		std::unique_lock lock(mutex);
		return cv.wait_for(lock, std::chrono::seconds(30), predicate);
	};

	const auto target = cdp->call("Target.createTarget", Json::object({ { "url", "about:blank" } }), error);
	CHECK(target.has_value());
	const auto attached = cdp->call("Target.attachToTarget", Json::object({ { "targetId", (*target)["targetId"].as_string() }, { "flatten", true } }), error);
	const std::string session = attached ? (*attached)["sessionId"].as_string() : std::string();
	CHECK(!session.empty());
	for (const char* domain : { "Page.enable", "Runtime.enable", "DOM.enable", "Overlay.enable" }) CHECK(cdp->call(domain, Json::object(), error, session).has_value());
	cdp->call("Emulation.setDeviceMetricsOverride", Json::object({ { "width", 900 }, { "height", 600 }, { "deviceScaleFactor", 1 }, { "mobile", false } }), error, session);
	cdp->call("Page.navigate", Json::object({ { "url", std::format("http://127.0.0.1:{}/index.html", port) } }), error, session);
	CHECK(wait_for([&] { return loaded; }));
	CHECK(wait_for([&] { return !console.empty(); }));
	{
		std::lock_guard lock(mutex);
		CHECK(!console.empty() && console[0].level == "error" && console[0].text == "fixture error 42");
	}

	// the picker: inspect mode, a click on the heading, the node it reports
	CHECK(cdp->call("Overlay.setInspectMode", Json::object({ { "mode", "searchForNode" }, { "highlightConfig", highlight_config() } }), error, session).has_value());
	const auto box = cdp->call("Runtime.evaluate",
		Json::object({ { "expression", "(() => { const r = document.querySelector('h1').getBoundingClientRect(); return { x: r.x + r.width / 2, y: r.y + r.height / 2 }; })()" },
			{ "returnByValue", true } }),
		error, session);
	const double x = box ? (*box)["result"]["value"]["x"].as_number() : 0, y = box ? (*box)["result"]["value"]["y"].as_number() : 0;
	CHECK(x > 0 && y > 0);
	for (const char* type : { "mouseMoved", "mousePressed", "mouseReleased" }) {
		Json ev = Json::object({ { "type", type }, { "x", x }, { "y", y }, { "button", std::string(type) == "mouseMoved" ? "none" : "left" }, { "clickCount", 1 } });
		cdp->call("Input.dispatchMouseEvent", std::move(ev), error, session);
	}
	CHECK(wait_for([&] { return backend_node != 0; }));

	std::promise<std::optional<PickedElement>> picked;
	inspect_node(cdp, session, Json::object({ { "backendNodeId", backend_node } }), true,
		[&](std::optional<PickedElement> e, std::string) { picked.set_value(std::move(e)); });
	auto future = picked.get_future();
	CHECK(future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
	const auto element = future.get();
	CHECK(element.has_value());
	if (element) {
		CHECK(element->chain.size() >= 4 && element->chain[0].tag == "h1" && element->text == "Orders");
		CHECK(element->selector == "app-orders > section.page > div.header > h1.title");
		CHECK(element->screenshot_png.size() > 100 && element->screenshot_png.substr(1, 3) == "PNG");
		bool found_style = false;
		for (const auto& [k, v] : element->styles) found_style = found_style || (k == "font-size" && v == "24px");
		CHECK(found_style);
		CHECK(element->frameworks.size() == 1 && element->frameworks[0].framework == "angular" && element->frameworks[0].component == "OrdersComponent" &&
			  element->frameworks[0].selector == "app-orders" && element->frameworks[0].owner);
		CHECK(!element->frameworks.empty() && element->frameworks[0].inputs.size() == 1 && element->frameworks[0].inputs[0].second == "\"Orders\"");

		// the workspace: searched on the disk as the editor's local host does
		WorkspaceIo io;
		io.read = [](const std::string& path, std::function<void(std::optional<std::string>)> done) {
			std::string text;
			done(files::read(fs::path(path), text) ? std::optional<std::string>(std::move(text)) : std::nullopt);
		};
		io.search = [](const std::string& root, const std::string& query, bool regex, const std::string& include, std::function<void(std::vector<WorkspaceHit>)> done) {
			text_search::TreeQuery q;
			q.root = fs::path(root);
			q.matcher = Matcher(query, SearchOptions{ true, false, regex });
			q.include = GlobList(include);
			q.skip_dir = &file_index::skipped_dir;
			std::vector<WorkspaceHit> hits;
			std::atomic<bool> cancelled{ false };
			text_search::search_tree(q, cancelled, [&](std::vector<text_search::FileHits>&& batch) {
				for (auto& f : batch)
					for (auto& h : f.hits) hits.push_back({ root + "/" + f.path, h.line + 1, h.preview });
			});
			done(std::move(hits));
		};
		std::vector<SourceCandidate> resolved;
		resolve_sources(*element, source_candidates(*element), { files::generic(work) }, io, [&](std::vector<SourceCandidate> r) { resolved = std::move(r); });
		CHECK(!resolved.empty() && resolved[0].file.ends_with("src/app/orders/orders.component.html") && resolved[0].line == 3);
		const std::string md = context_markdown(*element, resolved, files::generic(work));
		CHECK(md.find("src/app/orders/orders.component.html:3") != std::string::npos);
		CHECK(chip_label(*element, resolved) == "<h1.title> \xC2\xB7 orders.component.html:3");
	}

	// browser_dom_query's expression
	const auto query = cdp->call("Runtime.evaluate", Json::object({ { "expression", dom_query_expression("h1.title", 5) }, { "returnByValue", true } }), error, session);
	CHECK(query && (*query)["result"]["value"]["count"].as_int() == 1 && (*query)["result"]["value"]["matches"][0]["text"].as_string() == "Orders");

	cdp->close();
	browser.stop();
	CHECK(!browser.running());
	server->terminate();
	server.reset();
}

} // namespace

int main() {
	const fs::path dir = fs::temp_directory_path() / "odin_browser_tests";
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	test_websocket();
	test_cdp();
	test_chrome_output();
	test_selectors();
	test_payloads();
	test_templates();
	test_source_maps();
	test_console();
	test_links();
	test_markdown();
	test_resolver();
	if (!std::getenv("EDITOR_NO_BROWSER")) test_end_to_end(dir);
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
