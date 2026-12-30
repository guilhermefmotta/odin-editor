// The plugin marketplace (P5, docs/plans/plugins.md G2): semver and API ranges, index.json, search,
// updates, the kill switch, the index cache (ETag / If-Modified-Since, offline), package verification
// (SHA-256, Ed25519, trust on first use, key change) and install / update through the store, all
// against the sample index of tests/fixtures/plugins-index (file:// and fake fetchers: no network).
#include "account/crypto.hpp"
#include "core/files.hpp"
#include "plugins/plugin_index.hpp"
#include "plugins/plugin_market.hpp"
#include "plugins/plugin_verify.hpp"

extern "C" {
#include "monocypher-ed25519.h"
}

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

using namespace ed;
using namespace ed::plugins;
namespace fs = std::filesystem;

const fs::path kFixtures = fs::path(SOURCE_DIR) / "tests" / "fixtures" / "plugins-index";

std::string file_url(const fs::path& p) {
	std::string g = files::generic(fs::absolute(p));
	return g.starts_with("/") ? "file://" + g : "file:///" + g;
}

fs::path temp_dir(const char* name) {
	const fs::path dir = fs::temp_directory_path() /
		("odin-market-" + std::string(name) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::create_directories(dir);
	return dir;
}

Index fixture_index(const char* file = "index.json") {
	const LoadResult r = load_index(file_url(kFixtures / file), temp_dir("idx"), default_fetch, 1000);
	if (!r.index) std::printf("cannot load %s: %s\n", file, r.error.c_str());
	return r.index ? *r.index : Index{};
}

// who is asked before an install. (No switch of the editor is a parameter: bypassing the engines' tool
// prompts grants a plugin nothing)
void test_must_ask() {
	const std::vector<std::string> none, more = { "network:api.github.com" };
	CHECK(must_ask("index", true, false, none) && must_ask("index", false, false, none)); // a first install: always
	CHECK(must_ask("index", false, true, more) && !must_ask("index", true, true, none)); // an update: when it wants more
	CHECK(must_ask("file", false, false, { "native" }) && must_ask("folder", false, true, { "native" })); // native code: whatever else says no
	CHECK(must_ask("file", true, false, none) && must_ask("url", true, true, none) && !must_ask("file", false, false, more));
}

void test_semver() {
	const auto v = SemVer::parse("1.2.3");
	CHECK(v && v->major == 1 && v->minor == 2 && v->patch == 3 && v->pre.empty());
	CHECK(SemVer::parse("v2.0.0-beta.1+build.5") && SemVer::parse("v2.0.0-beta.1+build.5")->pre == "beta.1");
	CHECK(!SemVer::parse("1.2"));
	CHECK(!SemVer::parse("01.2.3"));
	CHECK(!SemVer::parse("1.2.x"));
	CHECK(!SemVer::parse("abc"));
	auto lt = [](const char* a, const char* b) { return *SemVer::parse(a) < *SemVer::parse(b); };
	CHECK(lt("1.0.0", "1.0.1"));
	CHECK(lt("1.9.9", "1.10.0"));
	CHECK(lt("1.0.0-alpha", "1.0.0"));
	CHECK(lt("1.0.0-alpha", "1.0.0-alpha.1"));
	CHECK(lt("1.0.0-alpha.1", "1.0.0-alpha.beta"));
	CHECK(lt("1.0.0-beta.2", "1.0.0-beta.11"));
	CHECK(lt("1.0.0-rc.1", "1.0.0"));
	CHECK(SemVer::parse("1.0.0+a")->compare(*SemVer::parse("1.0.0+b")) == 0);
	CHECK(SemVer::parse("3.4.5-x")->str() == "3.4.5-x");
}

void test_ranges() {
	// caret: the plugin API ranges
	CHECK(satisfies("^1", "1.0.0"));
	CHECK(satisfies("^1", "1.99.3"));
	CHECK(!satisfies("^1", "2.0.0"));
	CHECK(!satisfies("^1", "0.9.0"));
	CHECK(satisfies("^1.2", "1.2.0") && !satisfies("^1.2", "1.1.9"));
	CHECK(satisfies("^1.2.3", "1.2.3") && satisfies("^1.2.3", "1.9.0") && !satisfies("^1.2.3", "1.2.2"));
	CHECK(satisfies("^0.2.3", "0.2.9") && !satisfies("^0.2.3", "0.3.0"));
	CHECK(satisfies("^0.0.3", "0.0.3") && !satisfies("^0.0.3", "0.0.4"));
	CHECK(satisfies("^0", "0.9.9") && !satisfies("^0", "1.0.0"));
	CHECK(!satisfies("^2", "1.0.0"));
	// tilde, comparators, x-ranges, OR
	CHECK(satisfies("~1.2.3", "1.2.9") && !satisfies("~1.2.3", "1.3.0"));
	CHECK(satisfies("~1", "1.9.0") && !satisfies("~1", "2.0.0"));
	CHECK(satisfies(">=1.0.0 <2", "1.5.0") && !satisfies(">=1.0.0 <2", "2.0.0"));
	CHECK(satisfies(">= 1.2 < 1.4", "1.3.1"));
	CHECK(satisfies(">1", "2.0.0") && !satisfies(">1", "1.9.9"));
	CHECK(satisfies("<=1.2", "1.2.9") && !satisfies("<=1.2", "1.3.0"));
	CHECK(satisfies("1.x", "1.4.0") && !satisfies("1.x", "2.0.0"));
	CHECK(satisfies("1.2", "1.2.7") && !satisfies("1.2", "1.3.0"));
	CHECK(satisfies("1.2.3", "1.2.3") && !satisfies("1.2.3", "1.2.4"));
	CHECK(satisfies("=1.2.3", "1.2.3"));
	CHECK(satisfies("*", "7.0.0") && satisfies("", "0.0.1"));
	CHECK(satisfies("^1 || ^3", "3.1.0") && !satisfies("^1 || ^3", "2.0.0"));
	// prereleases only when the range names one of that version
	CHECK(!satisfies("^1", "1.5.0-beta"));
	CHECK(satisfies(">=1.5.0-alpha <2", "1.5.0-beta"));
	CHECK(!satisfies(">=1.5.0-alpha <2", "1.6.0-beta"));
	// malformed
	CHECK(!valid_api_range("^x.1"));
	CHECK(!valid_api_range("1.2.3 - 2"));
	CHECK(!valid_api_range(">="));
	CHECK(!satisfies("garbage", "1.0.0"));
	CHECK(valid_api_range("^1") && valid_api_range(">=1.0.0 <2.0.0") && valid_api_range("1.x || 2"));
}

void test_index() {
	std::string error;
	CHECK(!Index::parse("not json", &error) && !error.empty());
	CHECK(!Index::parse(R"({"version": 2, "plugins": []})", &error) && error.find("newer") != std::string::npos);
	CHECK(!Index::parse(R"({"version": 1})", &error));
	// bad entries skipped: an invalid id, a duplicate, a version without sha256 / with a bad number
	const auto small = Index::parse(R"({"version":1,"plugins":[
		{"id":"Bad Id","versions":[]},
		{"id":"a.b","name":"AB","versions":[
			{"version":"1.0.0","url":"x.odinplugin","sha256":"0000000000000000000000000000000000000000000000000000000000000000"},
			{"version":"1.2.0","url":"y.odinplugin","sha256":"short"},
			{"version":"nope","url":"z","sha256":"0000000000000000000000000000000000000000000000000000000000000000"},
			{"version":"1.1.0","url":"w.odinplugin","sha256":"0000000000000000000000000000000000000000000000000000000000000000","odin":"^2"}]},
		{"id":"a.b","name":"dup","versions":[]}],
		"revoked":[{"id":"a.b","versions":["1.0.0"],"reason":"bad"},{"id":"c.d"}]})");
	CHECK(small && small->plugins.size() == 1);
	if (small && !small->plugins.empty()) {
		const IndexPlugin& p = small->plugins.front();
		CHECK(p.name == "AB" && p.publisher == "a");
		CHECK(p.versions.size() == 2 && p.versions[0].version == "1.1.0"); // newest first
		CHECK(!resolve(*small, p)); // 1.1.0 needs API 2, 1.0.0 revoked
		CHECK(resolve(*small, p, "2.0.0") && resolve(*small, p, "2.0.0")->version == "1.1.0");
		CHECK(small->revoked_reason("a.b", "1.0.0") == std::optional<std::string>("bad"));
		CHECK(!small->revoked_reason("a.b", "1.1.0"));
		CHECK(small->revoked_reason("c.d", "9.9.9") == std::optional<std::string>("revoked by the index")); // every version
	}

	const Index index = fixture_index();
	CHECK(index.plugins.size() == 8);
	const IndexPlugin* hello = index.find("odin.hello-theme");
	CHECK(hello && hello->versions.size() == 2 && hello->tags.size() == 2);
	if (hello) {
		CHECK(resolve(index, *hello) && resolve(index, *hello)->version == "1.1.0");
		CHECK(hello->versions[0].url.starts_with("file://") && hello->versions[0].url.ends_with("packages/odin.hello-theme-1.1.0.odinplugin"));
		CHECK(hello->icon.starts_with("file://") && hello->icon.ends_with("icons/hello-theme.png"));
		CHECK(find_version(*hello, "1.0.0") && !find_version(*hello, "3.0.0"));
	}
	const IndexPlugin* future = index.find("odin.future-tools");
	CHECK(future && !resolve(index, *future)); // odin = "^2"
	CHECK(future && resolve(index, *future, "2.1.0"));
	CHECK(index.revoked_reason("odin.go-snippets", "0.9.0"));
	CHECK(!index.revoked_reason("odin.go-snippets", "1.0.0"));

	// revoked versions are skipped by resolve
	const Index v3 = fixture_index("index-v3.json");
	const IndexPlugin* h3 = v3.find("odin.hello-theme");
	CHECK(h3 && resolve(v3, *h3) && resolve(v3, *h3)->version == "1.0.0");
	CHECK(v3.revoked_reason("odin.hello-theme", "1.1.0") && v3.revoked_reason("odin.hello-theme", "1.1.0")->find("kill switch") != std::string::npos);

	// relative URLs
	CHECK(resolve_url("https://raw.githubusercontent.com/o/r/main/index.json", "packages/a.odinplugin") ==
		"https://raw.githubusercontent.com/o/r/main/packages/a.odinplugin");
	CHECK(resolve_url("https://h.example/a/b/index.json", "../c.png") == "https://h.example/a/c.png");
	CHECK(resolve_url("https://h.example/a/index.json?x=1", "/root.png") == "https://h.example/root.png");
	CHECK(resolve_url("file:///tmp/ix/index.json", "./p/x.odinplugin") == "file:///tmp/ix/p/x.odinplugin");
	CHECK(resolve_url("https://h/index.json", "https://other/x") == "https://other/x");
	CHECK(file_url_path("file:///C:/odin/index.json") == "C:/odin/index.json");
	CHECK(file_url_path("file:///tmp/a%20b/index.json") == "/tmp/a b/index.json");
}

void test_search_updates() {
	const Index index = fixture_index();
	auto ids = [&](std::string_view q) {
		std::vector<std::string> out;
		for (size_t i : search(index, q)) out.push_back(index.plugins[i].id);
		return out;
	};
	const auto all = ids("");
	CHECK(all.size() == index.plugins.size() && all.front() == "odin.bad-signature"); // by name
	const auto docker = ids("docker");
	CHECK(docker.size() >= 2 && docker[0] == "acme.docker-tools");
	CHECK(std::find(docker.begin(), docker.end(), "acme.compose-lint") != docker.end());
	const auto theme = ids("#theme");
	CHECK(!theme.empty() && theme[0] == "odin.hello-theme");
	CHECK(ids("gh status").size() >= 1 && ids("gh status")[0] == "odin.gh-status");
	CHECK(ids("zzzzqqq").empty());
	// a match in the description only ranks below one in the name
	const auto pull = ids("pull requests");
	CHECK(pull.size() == 1 && pull[0] == "odin.gh-status");

	const std::map<std::string, std::string> installed = { { "odin.hello-theme", "1.0.0" }, { "odin.go-snippets", "1.0.0" }, { "odin.gh-status", "1.1.0" },
		{ "not.listed", "1.0.0" } };
	const auto up = updates(index, installed);
	CHECK(up.size() == 1 && up[0].id == "odin.hello-theme" && up[0].from == "1.0.0" && up[0].to == "1.1.0");
	const Index v3 = fixture_index("index-v3.json");
	CHECK(updates(v3, installed).empty()); // 1.1.0 revoked: no update to it
	const auto rev = revoked_installed(v3, { { "odin.hello-theme", "1.1.0" } });
	CHECK(rev.size() == 1 && rev[0].id == "odin.hello-theme" && rev[0].version == "1.1.0" && !rev[0].reason.empty());
	CHECK(revoked_installed(v3, { { "odin.hello-theme", "1.0.0" } }).empty());
}

void test_cache() {
	const fs::path cache = temp_dir("cache");
	const std::string body = R"({"version":1,"plugins":[{"id":"a.b","versions":[{"version":"1.0.0","url":"p/a.odinplugin","sha256":"0000000000000000000000000000000000000000000000000000000000000000"}]}]})";
	std::vector<FetchRequest> seen;
	int mode = 0; // 0: 200 with an ETag, 1: 304, 2: offline, 3: invalid body, 4: 200 again
	Fetcher fake = [&](const FetchRequest& r) {
		seen.push_back(r);
		FetchResponse out;
		if (mode == 0 || mode == 4) {
			out.status = 200;
			out.body = body;
			out.headers["etag"] = mode == 0 ? "\"v1\"" : "\"v2\"";
			out.headers["last-modified"] = "Tue, 29 Dec 2026 10:00:00 GMT";
		} else if (mode == 1) out.status = 304;
		else if (mode == 2) out.error = "Could not resolve host";
		else {
			out.status = 200;
			out.body = "<html>rate limited</html>";
		}
		return out;
	};
	const std::string url = "https://example.invalid/index.json";
	LoadResult r = load_index(url, cache, fake, 100);
	CHECK(r.index && !r.from_cache && !r.offline && r.fetched_at == 100);
	CHECK(seen.size() == 1 && seen[0].headers.empty());
	CHECK(r.index && r.index->plugins[0].versions[0].url == "https://example.invalid/p/a.odinplugin");
	mode = 1;
	r = load_index(url, cache, fake, 200);
	CHECK(r.index && r.from_cache && !r.offline && r.fetched_at == 200);
	bool etag = false, since = false;
	for (const auto& [k, v] : seen.back().headers) {
		etag = etag || (k == "If-None-Match" && v == "\"v1\"");
		since = since || (k == "If-Modified-Since" && v == "Tue, 29 Dec 2026 10:00:00 GMT");
	}
	CHECK(etag && since);
	mode = 2;
	r = load_index(url, cache, fake, 300);
	CHECK(r.index && r.from_cache && r.offline && r.error.find("resolve") != std::string::npos && r.fetched_at == 200);
	mode = 3;
	r = load_index(url, cache, fake, 400);
	CHECK(r.index && r.offline && r.error.find("not valid") != std::string::npos); // the cache kept
	// the 304 kept the validators
	mode = 1;
	load_index(url, cache, fake, 500);
	bool still = false;
	for (const auto& [k, v] : seen.back().headers) still = still || (k == "If-None-Match" && v == "\"v1\"");
	CHECK(still);
	// another URL: no conditional request, no cache shown when it fails
	mode = 2;
	r = load_index("https://other.invalid/index.json", cache, fake, 600);
	CHECK(!r.index && r.offline);
	CHECK(seen.back().headers.empty());
	CHECK(cached_index(url, cache).index); // a failed fetch of another URL leaves the cache as it was
	// file:// through the default fetcher: Last-Modified from the file, then 304
	const fs::path dir = temp_dir("file");
	files::write(dir / "index.json", body);
	const fs::path cache2 = temp_dir("cache2");
	const std::string furl = file_url(dir / "index.json");
	r = load_index(furl, cache2, default_fetch, 1);
	CHECK(r.index && !r.from_cache);
	r = load_index(furl, cache2, default_fetch, 2);
	CHECK(r.index && r.from_cache && !r.offline); // 304
	fs::remove(dir / "index.json");
	r = load_index(furl, cache2, default_fetch, 3);
	CHECK(r.index && r.offline); // gone: the cache
	CHECK(default_fetch({ .url = file_url(dir / "missing.json") }).status == 404);
}

void test_verify() {
	const Index index = fixture_index();
	auto package = [&](const char* id) {
		const IndexPlugin* p = index.find(id);
		std::string data;
		if (p) files::read(fs::path(file_url_path(p->versions.front().url)), data);
		return std::make_pair(p, data);
	};
	KeyStore keys;
	auto [hello, hello_data] = package("odin.hello-theme");
	CHECK(hello && !hello_data.empty());
	if (!hello) return;
	const IndexVersion& hv = hello->versions.front();
	Verdict v = verify_package(hello_data, hv.sha256, hv.signature, hello->publisher, hv.publisher_key, keys);
	CHECK(v.ok && v.signature_ok && v.trust == Trust::FirstUse && v.sha256 == hv.sha256);
	keys.pin("odin", hv.publisher_key);
	v = verify_package(hello_data, hv.sha256, hv.signature, "odin", hv.publisher_key, keys);
	CHECK(v.ok && v.trust == Trust::Pinned);
	// a flipped byte: the hash differs
	std::string bad = hello_data;
	bad[bad.size() / 2] ^= 1;
	v = verify_package(bad, hv.sha256, hv.signature, "odin", hv.publisher_key, keys);
	CHECK(!v.ok && v.error.find("SHA-256") != std::string::npos);
	// the hash of the bad bytes but the original signature: the signature fails
	v = verify_package(bad, package_sha256(bad), hv.signature, "odin", hv.publisher_key, keys);
	CHECK(!v.ok && !v.signature_ok && v.error.find("signature") != std::string::npos);
	// the fixtures' tampered package and the one signed by another key
	auto [tampered, tampered_data] = package("odin.tampered");
	if (tampered) {
		const IndexVersion& tv = tampered->versions.front();
		v = verify_package(tampered_data, tv.sha256, tv.signature, "odin", tv.publisher_key, keys);
		CHECK(!v.ok && v.error.find("SHA-256") != std::string::npos);
	}
	auto [badsig, badsig_data] = package("odin.bad-signature");
	if (badsig) {
		const IndexVersion& bv = badsig->versions.front();
		v = verify_package(badsig_data, bv.sha256, bv.signature, "odin", bv.publisher_key, keys);
		CHECK(!v.ok && !v.signature_ok);
	}
	// no / malformed signature or key
	v = verify_package(hello_data, hv.sha256, "", "odin", hv.publisher_key, keys);
	CHECK(!v.ok && v.error.find("signature") != std::string::npos);
	v = verify_package(hello_data, hv.sha256, hv.signature, "odin", "bm90IGEga2V5", keys);
	CHECK(!v.ok && v.error.find("key") != std::string::npos);
	// key change: acme's two plugins are signed by two keys
	auto [docker, docker_data] = package("acme.docker-tools");
	auto [compose, compose_data] = package("acme.compose-lint");
	if (docker && compose) {
		const IndexVersion& dv = docker->versions.front();
		const IndexVersion& cv = compose->versions.front();
		CHECK(dv.publisher_key != cv.publisher_key);
		keys.pin("acme", dv.publisher_key);
		v = verify_package(compose_data, cv.sha256, cv.signature, "acme", cv.publisher_key, keys);
		CHECK(!v.ok && v.signature_ok && v.trust == Trust::Changed && v.error.find("new key") != std::string::npos);
		v = verify_package(compose_data, cv.sha256, cv.signature, "acme", cv.publisher_key, keys, true);
		CHECK(v.ok && v.trust == Trust::Changed);
	}
	// the key store on disk
	const fs::path dir = temp_dir("keys");
	CHECK(KeyStore::load(dir / "keys.json").keys.empty());
	CHECK(keys.save(dir / "keys.json"));
	const KeyStore back = KeyStore::load(dir / "keys.json");
	CHECK(back.pinned("odin") == hv.publisher_key && back.pinned("nobody").empty());
	CHECK(key_fingerprint(hv.publisher_key).size() == 19); // xxxx:xxxx:xxxx:xxxx
	CHECK(signed_message(" ABCDEF\n") == "abcdef");
}

void test_market() {
	const Index index = fixture_index();
	const fs::path root = temp_dir("market");
	MarketPaths paths;
	paths.store = root / "plugins";
	paths.keys = root / "plugins" / "keys.json";
	paths.packages = root / "cache" / "plugins";

	const IndexPlugin* hello = index.find("odin.hello-theme");
	const IndexPlugin* gh = index.find("odin.gh-status");
	CHECK(hello && gh);
	if (!hello || !gh) return;
	// install 1.0.0 (an older version by name)
	Prepared p = prepare(*hello, *find_version(*hello, "1.0.0"), default_fetch, paths);
	CHECK(p.ok && p.manifest.id == "odin.hello-theme" && p.manifest.version == "1.0.0" && p.permissions.empty());
	CHECK(p.readme.find("# Hello Theme") != std::string::npos);
	CHECK(p.verdict.trust == Trust::FirstUse);
	std::string error;
	CHECK(commit(p, {}, paths, &error));
	CHECK(fs::exists(paths.store / "odin.hello-theme" / "odin-plugin.toml"));
	CHECK(fs::exists(paths.store / "odin.hello-theme" / "themes" / "hello_dark.xml"));
	CHECK(fs::exists(paths.packages / "odin.hello-theme-1.0.0.odinplugin"));
	auto installed = installed_plugins(paths);
	CHECK(installed.count("odin.hello-theme") && installed["odin.hello-theme"].version == "1.0.0" && installed["odin.hello-theme"].source == "index" &&
		installed["odin.hello-theme"].enabled);
	CHECK(KeyStore::load(paths.keys).pinned("odin") == hello->versions.front().publisher_key);
	// the update
	auto up = updates(index, installed_versions(paths, true));
	CHECK(up.size() == 1 && up[0].to == "1.1.0");
	p = prepare(*hello, *resolve(index, *hello), default_fetch, paths);
	CHECK(p.ok && p.verdict.trust == Trust::Pinned && p.new_permissions.empty());
	CHECK(commit(p, {}, paths, &error));
	installed = installed_plugins(paths);
	CHECK(installed["odin.hello-theme"].version == "1.1.0");
	CHECK(!fs::exists(paths.store / "odin.hello-theme.new") && !fs::exists(paths.store / "odin.hello-theme.old"));
	std::string readme;
	files::read(paths.store / "odin.hello-theme" / "README.md", readme);
	CHECK(readme.find("1.1.0") != std::string::npos);
	CHECK(updates(index, installed_versions(paths, true)).empty());

	// permissions: all on install, only the new one on the update
	p = prepare(*gh, *find_version(*gh, "1.0.0"), default_fetch, paths);
	CHECK(p.ok && p.permissions.size() == 2 && p.new_permissions.size() == 2);
	CHECK(!commit(p, { "secrets" }, paths, &error) && error.find("network:api.github.com") != std::string::npos);
	CHECK(commit(p, p.permissions, paths, &error));
	p = prepare(*gh, *find_version(*gh, "1.1.0"), default_fetch, paths);
	CHECK(p.ok && p.permissions.size() == 3 && p.new_permissions.size() == 1 && p.new_permissions[0] == "process:spawn");
	CHECK(commit(p, p.permissions, paths, &error));
	installed = installed_plugins(paths);
	CHECK(installed["odin.gh-status"].granted.size() == 3);

	// refused: the tampered package, a bad signature, a download that fails
	const IndexPlugin* tampered = index.find("odin.tampered");
	p = prepare(*tampered, tampered->versions.front(), default_fetch, paths);
	CHECK(!p.ok && !p.key_changed && p.error.find("SHA-256") != std::string::npos);
	CHECK(!commit(p, {}, paths, &error));
	const IndexPlugin* badsig = index.find("odin.bad-signature");
	p = prepare(*badsig, badsig->versions.front(), default_fetch, paths);
	CHECK(!p.ok && p.error.find("signature") != std::string::npos);
	IndexVersion missing = hello->versions.front();
	missing.url = file_url(root / "nope.odinplugin");
	missing.version = "9.9.9";
	p = prepare(*hello, missing, default_fetch, paths);
	CHECK(!p.ok && p.error.find("download failed") != std::string::npos);
	// the manifest must be what the index says: 1.0.0's bytes listed as 1.1.0
	IndexVersion mislabeled = *find_version(*hello, "1.0.0");
	mislabeled.version = "1.1.5";
	p = prepare(*hello, mislabeled, default_fetch, paths);
	CHECK(!p.ok && p.error.find("not what the index lists") != std::string::npos);
	CHECK(!installed_plugins(paths).count("odin.tampered"));

	// key change: docker-tools pins acme's key, compose-lint (another key) is refused until accepted
	const IndexPlugin* docker = index.find("acme.docker-tools");
	const IndexPlugin* compose = index.find("acme.compose-lint");
	p = prepare(*docker, docker->versions.front(), default_fetch, paths);
	CHECK(p.ok && commit(p, p.permissions, paths, &error));
	p = prepare(*compose, compose->versions.front(), default_fetch, paths);
	CHECK(!p.ok && p.key_changed);
	p = prepare(*compose, compose->versions.front(), default_fetch, paths, true);
	CHECK(p.ok && commit(p, p.permissions, paths, &error));
	CHECK(KeyStore::load(paths.keys).pinned("acme") == compose->versions.front().publisher_key);

	// the kill switch: index-v3 revokes hello-theme 1.1.0 (installed): disabled once, with the reason
	const Index v3 = fixture_index("index-v3.json");
	const auto killed = apply_kill_switch(v3, paths);
	CHECK(killed.size() == 1 && killed[0].id == "odin.hello-theme");
	installed = installed_plugins(paths);
	CHECK(!installed["odin.hello-theme"].enabled && installed["odin.hello-theme"].revoked.find("kill switch") != std::string::npos);
	CHECK(installed["odin.gh-status"].enabled);
	CHECK(apply_kill_switch(v3, paths).empty()); // already disabled
	CHECK(!set_enabled("odin.hello-theme", true, paths)); // the user cannot switch it back on
	CHECK(!installed_plugins(paths)["odin.hello-theme"].enabled);
	// enabled behind its back (state.json edited, another code path): disabled again
	CHECK(Store(paths.store).set_enabled("odin.hello-theme", true));
	CHECK(apply_kill_switch(v3, paths).size() == 1 && !installed_plugins(paths)["odin.hello-theme"].enabled);
	// the revocation lifted: as it was before
	CHECK(apply_kill_switch(index, paths).empty());
	CHECK(installed_plugins(paths)["odin.hello-theme"].enabled && installed_plugins(paths)["odin.hello-theme"].revoked.empty());
	CHECK(apply_kill_switch(v3, paths).size() == 1);
	// and the index offers the version before it (1.0.0) as the way back: not an "update"
	CHECK(updates(v3, installed_versions(paths, true)).empty());

	// uninstall
	CHECK(!uninstall("odin.go-snippets", paths)); // not installed
	CHECK(uninstall("odin.gh-status", paths));
	CHECK(!fs::exists(paths.store / "odin.gh-status") && !installed_plugins(paths).count("odin.gh-status"));

	std::error_code ec;
	fs::remove_all(root, ec);
}

// ---- packages made here, signed with TEST-ONLY keys ----
// The keys come from fixed seeds written in this file: they protect nothing and must never sign a
// real plugin.

struct TestKey {
	uint8_t secret[64];
	std::string pub; // base64
	explicit TestKey(uint8_t fill) {
		uint8_t seed[32], pk[32];
		std::fill(std::begin(seed), std::end(seed), fill);
		crypto_ed25519_key_pair(secret, pk, seed);
		pub = account::base64_encode(std::string_view(reinterpret_cast<const char*>(pk), 32));
	}
	std::string sign(std::string_view message) const {
		uint8_t sig[64];
		crypto_ed25519_sign(sig, secret, reinterpret_cast<const uint8_t*>(message.data()), message.size());
		return account::base64_encode(std::string_view(reinterpret_cast<const char*>(sig), 64));
	}
};

using Files = std::vector<std::pair<std::string, std::string>>;

// a zip of stored entries, their names written as given (the hostile ones too)
std::string make_zip(const Files& entries) {
	auto put = [](std::string& out, uint32_t v, int bytes) {
		for (int i = 0; i < bytes; ++i) out += static_cast<char>((v >> (8 * i)) & 0xFF);
	};
	auto crc32 = [](std::string_view data) {
		uint32_t c = 0xFFFFFFFFu;
		for (unsigned char b : data) {
			c ^= b;
			for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
		}
		return ~c;
	};
	std::string out, central;
	for (const auto& [name, data] : entries) {
		const uint32_t offset = static_cast<uint32_t>(out.size()), size = static_cast<uint32_t>(data.size()), len = static_cast<uint32_t>(name.size());
		std::string common; // from "version needed" to the extra field's length
		put(common, 20, 2);
		put(common, 0, 2);
		put(common, 0, 2); // stored
		put(common, 0, 4);
		put(common, crc32(data), 4);
		put(common, size, 4);
		put(common, size, 4);
		put(common, len, 2);
		put(common, 0, 2);
		put(out, 0x04034b50, 4);
		out += common + name + data;
		put(central, 0x02014b50, 4);
		put(central, 20, 2);
		central += common;
		put(central, 0, 2);
		put(central, 0, 2);
		put(central, 0, 2);
		put(central, 0, 4);
		put(central, offset, 4);
		central += name;
	}
	const uint32_t at = static_cast<uint32_t>(out.size());
	out += central;
	put(out, 0x06054b50, 4);
	put(out, 0, 4);
	put(out, static_cast<uint32_t>(entries.size()), 2);
	put(out, static_cast<uint32_t>(entries.size()), 2);
	put(out, static_cast<uint32_t>(central.size()), 4);
	put(out, at, 4);
	put(out, 0, 2);
	return out;
}

std::string manifest(const std::string& id, const std::string& version, const std::string& publisher, const std::string& extra = {}) {
	return "id = \"" + id + "\"\nname = \"T\"\nversion = \"" + version + "\"\ndescription = \"d\"\npublisher = \"" + publisher +
		"\"\nlicense = \"MIT\"\nodin = \"^1\"\npermissions = []\n" + extra;
}

// a server of made packages: the index entry of each, and how often each was fetched
struct Shop {
	std::map<std::string, std::string> files;
	int fetches = 0;
	Fetcher fetch() {
		return [this](const FetchRequest& r) {
			++fetches;
			FetchResponse out;
			const auto it = files.find(r.url);
			out.status = it == files.end() ? 404 : 200;
			if (it != files.end()) out.body = it->second;
			return out;
		};
	}
	std::pair<IndexPlugin, IndexVersion> list(const std::string& id, const std::string& version, const TestKey& key, const Files& entries) {
		IndexPlugin p;
		p.id = id;
		p.name = id;
		p.publisher = id.substr(0, id.find('.'));
		IndexVersion v;
		v.version = version;
		const std::string zip = make_zip(entries);
		v.url = "https://shop.invalid/" + id + "-" + version + "-" + package_sha256(zip).substr(0, 8);
		v.sha256 = package_sha256(zip);
		v.signature = key.sign(signed_message(v.sha256));
		v.publisher_key = key.pub;
		files[v.url] = zip;
		p.versions.push_back(v);
		return { p, v };
	}
};

size_t files_under(const fs::path& dir) {
	size_t n = 0;
	std::error_code ec;
	for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
		if (it->is_regular_file(ec)) ++n;
	return n;
}

void test_attacks() {
	const TestKey alice(1), mallory(2);
	Shop shop;
	const Fetcher fetch = shop.fetch();
	auto fresh = [](const fs::path& root) {
		MarketPaths paths;
		paths.store = root / "deep" / "config" / "plugins";
		paths.keys = paths.store / "keys.json";
		paths.packages = root / "deep" / "config" / "cache" / "plugins";
		return paths;
	};
	std::string error;

	// a good one first: the packages made here are otherwise accepted
	const fs::path root = temp_dir("attack");
	const MarketPaths paths = fresh(root);
	const auto [good, good_v] = shop.list("alice.good", "1.0.0", alice, { { "odin-plugin.toml", manifest("alice.good", "1.0.0", "alice") }, { "a/b.txt", "hi" } });
	Prepared p = prepare(good, good_v, fetch, paths);
	CHECK(p.ok);
	CHECK(commit(p, {}, paths, &error));
	CHECK(fs::exists(paths.store / "alice.good" / "a" / "b.txt"));
	CHECK(KeyStore::load(paths.keys).pinned("alice") == alice.pub);

	// --- a path escaping the zip: correctly hashed and signed, still refused, nothing written ---
	const std::vector<std::string> escapes = { "../escape.txt", "../../escape.txt", "a/../../escape.txt", "a/..", "..", "/tmp/odin-market-escape.txt", "..\\escape.txt",
		"a\\..\\..\\escape.txt", "C:/escape.txt", "C:escape.txt", "\\\\host\\share\\escape.txt", std::string("ok\0/../../escape.txt", 20) };
	for (size_t i = 0; i < escapes.size(); ++i) {
		// before and after the manifest: a refusal must not depend on the order
		for (const bool first : { true, false }) {
			const fs::path eroot = temp_dir("escape");
			const MarketPaths epaths = fresh(eroot);
			Files entries = { { "odin-plugin.toml", manifest("alice.escape", "1.0.0", "alice") }, { "readme.txt", "x" } };
			entries.insert(first ? entries.begin() : entries.end(), { escapes[i], "owned" });
			const auto [plugin, version] = shop.list("alice.escape", "1.0.0", alice, entries);
			const Prepared e = prepare(plugin, version, fetch, epaths);
			CHECK(e.verdict.ok); // the signature is good: it is the path that is refused
			CHECK(!e.ok && e.error.find("unsafe path") != std::string::npos);
			if (e.ok) std::printf("  accepted: %s\n", escapes[i].c_str());
			CHECK(!commit(e, {}, epaths, &error));
			CHECK(files_under(eroot) == 0); // nothing left anywhere, the staging folder included
			CHECK(installed_plugins(epaths).empty());
			std::error_code ec;
			fs::remove_all(eroot, ec);
		}
	}
	CHECK(!fs::exists("/tmp/odin-market-escape.txt"));

	// an id that is a path cannot be listed at all
	const auto listed = Index::parse(R"({"version":1,"plugins":[{"id":"../evil","versions":[]},{"id":"a/b","versions":[]},{"id":"..","versions":[]},{"id":"a\\b","versions":[]}]})");
	CHECK(listed && listed->plugins.empty());

	// --- a bad hash: other bytes behind the same address, with a cached copy or without ---
	const auto [h, hv] = shop.list("alice.hash", "1.0.0", alice, { { "odin-plugin.toml", manifest("alice.hash", "1.0.0", "alice") } });
	const std::string original = shop.files[hv.url];
	shop.files[hv.url] = make_zip({ { "odin-plugin.toml", manifest("alice.hash", "1.0.0", "alice", "main = \"evil.lua\"\n") } });
	p = prepare(h, hv, fetch, paths);
	CHECK(!p.ok && !p.key_changed && p.error.find("SHA-256") != std::string::npos);
	CHECK(!fs::exists(paths.packages / "alice.hash-1.0.0.odinplugin")); // a refused package is not cached
	CHECK(!commit(p, {}, paths, &error));
	shop.files[hv.url] = original;
	p = prepare(h, hv, fetch, paths);
	CHECK(p.ok);
	const int fetched = shop.fetches;
	CHECK(prepare(h, hv, fetch, paths).ok && shop.fetches == fetched); // the cache
	files::write(paths.packages / "alice.hash-1.0.0.odinplugin", "poisoned"); // a cached copy changed on disk
	CHECK(prepare(h, hv, fetch, paths).ok && shop.fetches == fetched + 1);
	// bytes changed after prepare(): commit() checks them again
	Prepared swapped = p;
	swapped.package += "x";
	CHECK(!commit(swapped, {}, paths, &error) && error.find("SHA-256") != std::string::npos);
	CHECK(!installed_plugins(paths).count("alice.hash"));

	// --- a bad signature ---
	auto [s, sv] = shop.list("alice.sig", "1.0.0", mallory, { { "odin-plugin.toml", manifest("alice.sig", "1.0.0", "alice") } });
	sv.publisher_key = alice.pub; // signed by mallory, says alice
	p = prepare(s, sv, fetch, paths, true); // even with "trust the new key"
	CHECK(!p.ok && !p.key_changed && !p.verdict.signature_ok);
	CHECK(!commit(p, {}, paths, &error));
	sv.signature = good_v.signature; // alice's signature of another package
	CHECK(!prepare(s, sv, fetch, paths, true).ok);
	sv.signature.clear();
	CHECK(!prepare(s, sv, fetch, paths, true).ok);
	// keys of small order: a "signature" anyone can write (R the identity, S zero) is accepted by plain
	// Ed25519 for some packages; such a key is never one
	const std::vector<std::string> weak = { std::string(32, '\0'), std::string("\x01") + std::string(31, '\0'),
		std::string("\x26\xe8\x95\x8f\xc2\xb2\x27\xb0\x45\xc3\xf4\x89\xf2\xef\x98\xf0\xd5\xdf\xac\x05\xd3\xc6\x33\x39\xb1\x38\x02\x88\x6d\x53\xfc\x05", 32),
		std::string("\xc7\x17\x6a\x70\x3d\x4d\xd8\x4f\xba\x3c\x0b\x76\x0d\x10\x67\x0f\x2a\x20\x53\xfa\x2c\x39\xcc\xc6\x4e\xc7\xfd\x77\x92\xac\x03\x7a", 32),
		"\xec" + std::string(30, '\xff') + "\x7f" };
	const std::string forged = std::string("\x01") + std::string(63, '\0');
	for (const std::string& key : weak) {
		bool forgeable = false;
		for (int i = 0; i < 400 && !forgeable; ++i) {
			const std::string data = "package " + std::to_string(i), sha = package_sha256(data);
			forgeable = account::ed25519_verify(key, forged, sha);
			CHECK(!verify_package(data, sha, account::base64_encode(forged), "x", account::base64_encode(key), KeyStore{}, true).ok);
		}
		CHECK(forgeable); // the raw check really does accept it: the refusal above is what protects
	}

	// --- a changed publisher key ---
	const auto [k, kv] = shop.list("alice.good", "1.1.0", mallory, { { "odin-plugin.toml", manifest("alice.good", "1.1.0", "alice") } });
	p = prepare(k, kv, fetch, paths);
	CHECK(!p.ok && p.key_changed && p.verdict.trust == Trust::Changed);
	CHECK(!commit(p, {}, paths, &error));
	CHECK(installed_plugins(paths)["alice.good"].version == "1.0.0");
	CHECK(KeyStore::load(paths.keys).pinned("alice") == alice.pub); // the refusal did not touch the pin
	// naming another publisher does not get around the pinned key
	IndexPlugin renamed = k;
	renamed.publisher = "mallory";
	p = prepare(renamed, kv, fetch, paths);
	CHECK(!p.ok && p.error.find("another publisher") != std::string::npos);
	const auto [m, mv] = shop.list("alice.other", "1.0.0", alice, { { "odin-plugin.toml", manifest("alice.other", "1.0.0", "mallory") } });
	p = prepare(m, mv, fetch, paths);
	CHECK(!p.ok && p.error.find("publisher is mallory") != std::string::npos);
	// two plugins checked before any install (both "first use"), signed by two keys: the second
	// install must not replace the key the first one pinned
	{
		const fs::path r2 = temp_dir("race");
		const MarketPaths p2 = fresh(r2);
		const auto [a, av] = shop.list("bob.one", "1.0.0", alice, { { "odin-plugin.toml", manifest("bob.one", "1.0.0", "bob") } });
		const auto [b, bv] = shop.list("bob.two", "1.0.0", mallory, { { "odin-plugin.toml", manifest("bob.two", "1.0.0", "bob") } });
		const Prepared pa = prepare(a, av, fetch, p2), pb = prepare(b, bv, fetch, p2);
		CHECK(pa.ok && pb.ok && pb.verdict.trust == Trust::FirstUse);
		CHECK(commit(pa, {}, p2, &error));
		CHECK(!commit(pb, {}, p2, &error) && error.find("new key") != std::string::npos);
		CHECK(!installed_plugins(p2).count("bob.two") && KeyStore::load(p2.keys).pinned("bob") == alice.pub);
		// accepted explicitly: installed, the new key pinned
		const Prepared accepted = prepare(b, bv, fetch, p2, true);
		CHECK(accepted.ok && commit(accepted, {}, p2, &error));
		CHECK(KeyStore::load(p2.keys).pinned("bob") == mallory.pub);
		// a damaged keys.json is not "no key pinned yet"
		files::write(p2.keys, "{ \"bob\": ");
		CHECK(KeyStore::load(p2.keys).broken);
		const Prepared broken = prepare(b, bv, fetch, p2, true);
		CHECK(!broken.ok && broken.error.find("keys.json") != std::string::npos);
		CHECK(!commit(accepted, {}, p2, &error));
		std::string text;
		files::read(p2.keys, text);
		CHECK(text == "{ \"bob\": "); // left for the user to repair
		std::error_code ec;
		fs::remove_all(r2, ec);
	}

	// --- the rest of the package's checks ---
	const auto [api, apiv] = shop.list("alice.api", "1.0.0", alice, { { "odin-plugin.toml", "id = \"alice.api\"\nname = \"T\"\nversion = \"1.0.0\"\npublisher = \"alice\"\nodin = \"^2\"\n" } });
	CHECK(!prepare(api, apiv, fetch, paths).ok); // the index says ^1, the package needs ^2
	const auto [none, nonev] = shop.list("alice.none", "1.0.0", alice, { { "main.lua", "" } });
	p = prepare(none, nonev, fetch, paths);
	CHECK(!p.ok && p.error.find("odin-plugin.toml") != std::string::npos);
	shop.files["https://shop.invalid/junk"] = "not a zip";
	IndexVersion junk;
	junk.version = "1.0.0";
	junk.url = "https://shop.invalid/junk";
	junk.sha256 = package_sha256("not a zip");
	junk.signature = alice.sign(junk.sha256);
	junk.publisher_key = alice.pub;
	IndexPlugin jp = none;
	jp.id = "alice.junk";
	p = prepare(jp, junk, fetch, paths);
	CHECK(p.verdict.ok && !p.ok && p.error.find("not a plugin package") != std::string::npos);

	// an index from the web cannot point at local files or a network share
	auto web = Index::parse(R"({"version":1,"plugins":[{"id":"a.b","icon":"file:////host/share/i.png","versions":[
		{"version":"1.0.0","url":"file:///etc/x","sha256":"0000000000000000000000000000000000000000000000000000000000000000"},
		{"version":"1.1.0","url":"p/x.odinplugin","sha256":"0000000000000000000000000000000000000000000000000000000000000000"}]}]})");
	CHECK(web.has_value());
	if (web) {
		web->resolve_urls("https://h.example/index.json");
		CHECK(web->plugins[0].icon.empty() && web->plugins[0].versions.size() == 1 && web->plugins[0].versions[0].version == "1.1.0");
	}

	// the kill switch on a plugin the user had disabled: stays disabled when the revocation is lifted
	CHECK(set_enabled("alice.good", false, paths));
	Index kill;
	kill.revoked.push_back({ "alice.good", {}, "bad" });
	CHECK(apply_kill_switch(kill, paths).size() == 1);
	CHECK(installed_plugins(paths)["alice.good"].revoked == "bad");
	CHECK(apply_kill_switch(Index{}, paths).empty());
	CHECK(!installed_plugins(paths)["alice.good"].enabled && installed_plugins(paths)["alice.good"].revoked.empty());
	// an update that replaces a version the kill switch disabled brings an enabled plugin back
	CHECK(set_enabled("alice.good", true, paths));
	CHECK(apply_kill_switch(kill, paths).size() == 1 && !installed_plugins(paths)["alice.good"].enabled);
	const auto [fix, fixv] = shop.list("alice.good", "1.0.1", alice, { { "odin-plugin.toml", manifest("alice.good", "1.0.1", "alice") } });
	p = prepare(fix, fixv, fetch, paths);
	CHECK(p.ok && commit(p, {}, paths, &error));
	CHECK(installed_plugins(paths)["alice.good"].enabled && installed_plugins(paths)["alice.good"].version == "1.0.1");
	CHECK(!fs::exists(paths.store / "alice.good" / "a")); // the old version's files are gone

	std::error_code ec;
	fs::remove_all(root, ec);
}

void test_settings() {
	CHECK(index_setting("theme = \"x\"\n[plugins]\n# the marketplace\nindex = \"file:///tmp/i.json\" # local\n") == "file:///tmp/i.json");
	CHECK(index_setting("[plugins.acme]\nindex = \"no\"\n").empty());
	CHECK(index_setting("plugins.index = 'https://x/i.json'\n") == "https://x/i.json");
	CHECK(index_setting("").empty());
	const auto rec = parse_recommendations("# x\nrecommended = [\n  \"a.b\", # first\n  'c.d',\n  \"a.b\",\n]\n");
	CHECK(rec.size() == 2 && rec[0] == "a.b" && rec[1] == "c.d");
	CHECK(parse_recommendations("not_recommended = [\"x\"]").empty());
	const auto ws = recommended_for({ kFixtures / "workspace", kFixtures / "nope" });
	CHECK(ws.size() == 2 && ws[0] == "odin.go-snippets" && ws[1] == "odin.gh-status");
}

} // namespace

int main() {
	test_must_ask();
	test_semver();
	test_ranges();
	test_index();
	test_search_updates();
	test_cache();
	test_verify();
	test_market();
	test_attacks();
	test_settings();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
