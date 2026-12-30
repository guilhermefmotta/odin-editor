// The plugin marketplace's index (docs/plans/plugins.md F4, G2): a public GitHub repo's index.json,
// whose URL is the `[plugins] index` setting of editor.toml. This module:
// - parses index.json ({ version: 1, plugins: [...], revoked: [...] });
// - resolves versions: semver, and npm-style ranges for a version's `odin = "^1"` against the plugin
//   API version of this editor;
// - fetches it with ETag / If-Modified-Since and caches it in <config>/cache/plugins-index/ (offline:
//   the cache is used, marked offline);
// - searches it with the editor's fzf port (core/fuzzy);
// - finds the updates of the installed plugins and the installed versions the index revoked (the
//   kill switch: the caller disables them with a notice);
// - reads the project's recommendations (<root>/.odin/plugins.toml, `recommended = [...]`).
// Fetching goes through a Fetcher, so tests serve file:// URLs or answer with a fake (no network).
#pragma once

#include "core/config_plugins.hpp"
#include "plugins/manifest.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::plugins {

namespace fs = std::filesystem;

// The plugin API version this editor implements (the manifests' `odin` range admits it)
inline constexpr const char* kPluginApiVersion = kApiVersion;
// The default `[plugins] index` (placeholder repo, G2)
inline constexpr const char* kDefaultIndexUrl = kDefaultPluginsIndex;

// ---------------------------------------------------------------------------
//  semver
// ---------------------------------------------------------------------------

struct SemVer {
	int major = 0, minor = 0, patch = 0;
	std::string pre; // "beta.1" (build metadata after '+' is dropped)

	// "1.2.3", "v1.2.3", "1.2.3-beta.1+build"; nullopt for anything else
	static std::optional<SemVer> parse(std::string_view text);
	// semver precedence: <0, 0, >0
	int compare(const SemVer& other) const;
	bool operator<(const SemVer& o) const { return compare(o) < 0; }
	bool operator==(const SemVer& o) const { return compare(o) == 0; }
	std::string str() const;
};

// npm-style ranges: "^1", "^1.2.3", "~1.2", ">=1.0.0 <2", "1.x", "1.2.3", "=1.2.3", "*", "", "a || b".
// A prerelease version satisfies a range only when one of its comparators names that version's
// major.minor.patch with a prerelease (npm's rule). false for a malformed range.
bool satisfies(std::string_view range, const SemVer& version);
bool satisfies(std::string_view range, std::string_view version);
// the range parses
bool valid_api_range(std::string_view range);

// ---------------------------------------------------------------------------
//  index.json
// ---------------------------------------------------------------------------

struct IndexVersion {
	std::string version;
	std::string odin = "^1"; // the plugin API range it needs
	std::string url;         // the .odinplugin (a release asset; file:// in tests)
	std::string sha256;
	std::string signature;   // ed25519, base64, over the sha256 (plugin_verify)
	std::string publisher_key;
};

struct IndexPlugin {
	std::string id, name, description, publisher, repo, icon;
	std::vector<std::string> tags;
	std::vector<IndexVersion> versions; // newest first once parsed
};

struct Revocation {
	std::string id;
	std::vector<std::string> versions; // empty or "*": every version
	std::string reason;
};

struct Index {
	int version = 1;
	std::vector<IndexPlugin> plugins;
	std::vector<Revocation> revoked;

	// nullopt (and `error`) for a document that is not an index; bad entries are skipped
	static std::optional<Index> parse(std::string_view json, std::string* error = nullptr);
	const IndexPlugin* find(std::string_view id) const;
	// why the index revoked that version ("" when it did not; a revocation without reason says so)
	std::optional<std::string> revoked_reason(std::string_view id, std::string_view version) const;
	// package and icon URLs written relative to the index ("packages/x.odinplugin") made absolute
	void resolve_urls(std::string_view index_url);
};

// `url` against the URL of the document it is in ("" base or an absolute url: `url` as is)
std::string resolve_url(std::string_view base, std::string_view url);

// the newest version of the plugin this editor can run (its `odin` range admits `api`) and that is not
// revoked; nullptr when none
const IndexVersion* resolve(const Index& index, const IndexPlugin& plugin, std::string_view api = kPluginApiVersion);
// one version by number (nullptr when absent)
const IndexVersion* find_version(const IndexPlugin& plugin, std::string_view version);

// the plugins matching `query` (fzf's extended syntax over name, id, publisher, tags, description),
// best first; the empty query: every plugin, by name
std::vector<size_t> search(const Index& index, std::string_view query);

struct Update {
	std::string id, from, to;
};
// installed: id -> version (the plugins installed from the index)
std::vector<Update> updates(const Index& index, const std::map<std::string, std::string>& installed, std::string_view api = kPluginApiVersion);

struct Revoked {
	std::string id, version, reason;
};
std::vector<Revoked> revoked_installed(const Index& index, const std::map<std::string, std::string>& installed);

// ---------------------------------------------------------------------------
//  fetching, the cache
// ---------------------------------------------------------------------------

struct FetchRequest {
	std::string url;
	std::vector<std::pair<std::string, std::string>> headers;
	long long max_bytes = 0; // 0: no limit
	int timeout_seconds = 30;
};

struct FetchResponse {
	int status = 0; // 0: no answer
	std::string body;
	std::map<std::string, std::string> headers; // lowercase names
	std::string error;
	bool ok() const { return status >= 200 && status < 300; }
};

using Fetcher = std::function<FetchResponse(const FetchRequest&)>;

// file:// URLs (and plain paths) read here, with the file's time as its Last-Modified (so
// If-Modified-Since answers 304); http(s) through curl (redirects followed: release assets redirect)
FetchResponse default_fetch(const FetchRequest& request);
// a file:// URL's path ("" when `url` is not one)
std::string file_url_path(std::string_view url);

fs::path default_cache_dir(); // <config>/cache/plugins-index

struct LoadResult {
	std::optional<Index> index;
	bool from_cache = false;   // the cached copy (304, or offline)
	bool offline = false;      // the index could not be fetched; the cache (if any) is shown
	std::string error;         // why it could not be fetched / read
	int64_t fetched_at = 0;    // when the copy shown was fetched (unix seconds)
};

// fetches `url` (conditionally when a copy of it is cached), caches the answer, falls back to the cache
LoadResult load_index(const std::string& url, const fs::path& cache_dir, const Fetcher& fetch, int64_t now);
// the cached copy of `url` only (no fetch): nullopt index when there is none
LoadResult cached_index(const std::string& url, const fs::path& cache_dir);

// ---------------------------------------------------------------------------
//  settings, project recommendations
// ---------------------------------------------------------------------------

// `[plugins] index = "..."` of an editor.toml's text ("" when not set)
std::string index_setting(std::string_view editor_toml);
// the recommendations of a workspace's folders (each folder's .odin/plugins.toml: parse_recommendations), deduplicated
std::vector<std::string> recommended_for(const std::vector<fs::path>& roots);

} // namespace ed::plugins
