#include "plugins/plugin_market.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>

namespace ed::plugins {

namespace {

// a file name of the id and version (letters, digits, - _ .)
std::string safe_name(std::string_view s) {
	std::string out;
	for (char c : s) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '_';
	return out;
}

// "acme" of "acme.docker-tools": who the pinned key belongs to
std::string publisher_of(std::string_view id) { return std::string(id.substr(0, id.find('.'))); }

std::string read_readme(const fs::path& dir) {
	std::error_code ec;
	for (const char* name : { "README.md", "readme.md", "README" }) {
		std::string text;
		if (fs::is_regular_file(dir / name, ec) && fs::file_size(dir / name, ec) <= (1u << 20) && files::read(dir / name, text)) return text;
	}
	return {};
}

// ---- revoked.json (beside the store's state.json, which only the store writes) ----

struct RevokedState {
	std::string version, reason;
	bool was_enabled = true;
};
using RevokedMap = std::map<std::string, RevokedState>;

// the kill switch runs on a worker, installs end on the UI thread
std::mutex& revoked_mutex() {
	static std::mutex m;
	return m;
}

RevokedMap read_revoked(const MarketPaths& paths) {
	RevokedMap out;
	std::string text;
	const auto j = files::read(paths.revoked(), text) ? Json::parse(text) : std::nullopt;
	if (!j || !j->is_object()) return out;
	for (const auto& [id, e] : j->members())
		if (e.is_object()) out[id] = { e["version"].as_string(), e["reason"].as_string_or("the index revoked it"), e["was_enabled"].as_bool(true) };
	return out;
}

bool write_revoked(const MarketPaths& paths, const RevokedMap& revoked) {
	Json j = Json::object();
	for (const auto& [id, r] : revoked) j.set(id, Json::object({ { "version", r.version }, { "reason", r.reason }, { "was_enabled", r.was_enabled } }));
	std::error_code ec;
	fs::create_directories(paths.store, ec);
	return files::write(paths.revoked(), j.dump() + "\n");
}

} // namespace

fs::path MarketPaths::default_store_dir() { return files::config_dir() / "plugins"; }
fs::path MarketPaths::files_cache_dir() { return files::config_dir() / "cache" / "plugins"; }

std::map<std::string, MarketInstalled> installed_plugins(const MarketPaths& paths) {
	std::map<std::string, MarketInstalled> out;
	const Store store(paths.store);
	const RevokedMap revoked = read_revoked(paths);
	for (const auto& [id, s] : store.state()) {
		MarketInstalled i{ s.version, s.source, s.enabled, s.granted, {} };
		if (const auto r = revoked.find(id); r != revoked.end() && r->second.version == s.version) i.revoked = r->second.reason;
		out[id] = std::move(i);
	}
	return out;
}

Prepared prepare(const IndexPlugin& plugin, const IndexVersion& version, const Fetcher& fetch, const MarketPaths& paths, bool accept_key) {
	Prepared p;
	p.id = plugin.id;
	p.version = version.version;
	p.publisher = publisher_of(plugin.id);
	p.publisher_key = version.publisher_key;
	p.source = version;
	if (plugin.publisher != p.publisher) {
		p.error = "the index lists " + plugin.id + " under another publisher (" + plugin.publisher + ")";
		return p;
	}
	const fs::path cached = paths.packages / (safe_name(plugin.id + "-" + version.version) + ".odinplugin");
	std::string data;
	// a cached copy is used only while it still matches the index (the index may have been fixed)
	bool from_cache = files::read(cached, data) && package_sha256(data) == signed_message(version.sha256);
	if (!from_cache) {
		FetchRequest request;
		request.url = version.url;
		request.max_bytes = 64ll << 20;
		request.timeout_seconds = 120;
		FetchResponse r = fetch ? fetch(request) : default_fetch(request);
		if (!r.ok()) {
			p.error = "download failed: " + (r.error.empty() ? "status " + std::to_string(r.status) : r.error);
			return p;
		}
		data = std::move(r.body);
	}
	p.verdict = verify_package(data, version.sha256, version.signature, p.publisher, version.publisher_key, KeyStore::load(paths.keys), accept_key);
	if (!p.verdict.ok) {
		p.error = p.verdict.error;
		p.key_changed = p.verdict.signature_ok && p.verdict.trust == Trust::Changed;
		return p;
	}
	// only bytes that verified are unpacked: staged to read the manifest and the README, then dropped
	Store store(paths.store);
	const auto staged = store.stage_bytes(data, p.error);
	if (!staged) return p;
	p.manifest = staged->manifest;
	p.readme = read_readme(staged->dir);
	store.discard(*staged);
	const Manifest& m = p.manifest;
	if (m.id != plugin.id || m.version != version.version) {
		p.error = "the package is " + m.id + " " + m.version + ", not what the index lists (" + plugin.id + " " + version.version + ")";
		return p;
	}
	if (!m.publisher.empty() && m.publisher != p.publisher) {
		p.error = "the package says its publisher is " + m.publisher + ", not " + p.publisher;
		return p;
	}
	if (!satisfies(std::string_view(m.odin), std::string_view(kPluginApiVersion))) {
		p.error = "the package needs plugin API " + m.odin + " (this Odin has " + kPluginApiVersion + ")";
		return p;
	}
	if (!from_cache) {
		std::error_code ec;
		fs::create_directories(paths.packages, ec);
		files::write(cached, data);
	}
	p.permissions = m.permissions;
	const auto it = store.state().find(plugin.id);
	for (const std::string& perm : p.permissions) {
		const bool granted = it != store.state().end() && std::find(it->second.granted.begin(), it->second.granted.end(), perm) != it->second.granted.end();
		if (!granted) p.new_permissions.push_back(perm);
	}
	p.package = std::move(data);
	p.ok = true;
	return p;
}

bool must_ask(std::string_view source, bool ask, bool installed, const std::vector<std::string>& new_permissions) {
	if (std::find(new_permissions.begin(), new_permissions.end(), "native") != new_permissions.end()) return true; // native code: always
	if (source == "index") return !installed || !new_permissions.empty();
	return ask;
}

std::optional<Staged> stage_prepared(const Prepared& prepared, const MarketPaths& paths, std::string& error) {
	if (!prepared.ok) {
		error = prepared.error.empty() ? "nothing to install" : prepared.error;
		return std::nullopt;
	}
	const Verdict verdict = verify_package(prepared.package, prepared.source.sha256, prepared.source.signature, prepared.publisher,
		prepared.source.publisher_key, KeyStore::load(paths.keys), prepared.verdict.trust == Trust::Changed);
	if (!verdict.ok) {
		error = verdict.error;
		return std::nullopt;
	}
	return Store(paths.store).stage_bytes(prepared.package, error);
}

bool pin_publisher(const Prepared& prepared, const MarketPaths& paths, std::string& error) {
	KeyStore keys = KeyStore::load(paths.keys);
	const std::string pinned = keys.pinned(prepared.publisher);
	if (keys.broken) error = "cannot read " + files::generic(paths.keys);
	else if (!pinned.empty() && same_key(pinned, prepared.source.publisher_key)) return true;
	else if (!pinned.empty() && prepared.verdict.trust != Trust::Changed) error = prepared.publisher + " signs with a new key since it was checked";
	else {
		// pinned before the install: a plugin is never installed with its key unrecorded
		keys.pin(prepared.publisher, prepared.source.publisher_key);
		if (keys.save(paths.keys)) return true;
		error = "cannot write " + files::generic(paths.keys);
	}
	return false;
}

void installed_from_index(const std::string& id, const MarketPaths& paths) {
	const std::lock_guard<std::mutex> lock(revoked_mutex());
	RevokedMap revoked = read_revoked(paths);
	const auto it = revoked.find(id);
	if (it == revoked.end()) return;
	if (it->second.was_enabled) Store(paths.store).set_enabled(id, true);
	revoked.erase(it);
	write_revoked(paths, revoked);
}

bool commit(const Prepared& prepared, const std::vector<std::string>& granted, const MarketPaths& paths, std::string* error) {
	auto fail = [&](std::string why) {
		if (error) *error = std::move(why);
		return false;
	};
	if (!prepared.ok) return fail(prepared.error.empty() ? "nothing to install" : prepared.error);
	for (const std::string& perm : prepared.permissions)
		if (std::find(granted.begin(), granted.end(), perm) == granted.end()) return fail("the permission " + perm + " was not granted");
	std::string why;
	auto staged = stage_prepared(prepared, paths, why);
	if (!staged) return fail(why);
	Store store(paths.store);
	if (!pin_publisher(prepared, paths, why)) {
		store.discard(*staged);
		return fail(why);
	}
	if (!store.commit(std::move(*staged), granted, "index", prepared.source.url, why)) return fail(why);
	installed_from_index(prepared.id, paths);
	return true;
}

bool uninstall(const std::string& id, const MarketPaths& paths, std::string* error) {
	std::string why;
	Store store(paths.store);
	if (!store.uninstall(id, why)) {
		if (error) *error = why;
		return false;
	}
	forget_revoked(id, paths);
	return true;
}

void forget_revoked(const std::string& id, const MarketPaths& paths) {
	const std::lock_guard<std::mutex> lock(revoked_mutex());
	RevokedMap revoked = read_revoked(paths);
	if (revoked.erase(id)) write_revoked(paths, revoked);
}

std::string revoked_reason(const std::string& id, const MarketPaths& paths) {
	const auto installed = installed_plugins(paths);
	const auto it = installed.find(id);
	return it == installed.end() ? std::string() : it->second.revoked;
}

bool set_enabled(const std::string& id, bool enabled, const MarketPaths& paths) {
	const auto installed = installed_plugins(paths);
	const auto it = installed.find(id);
	if (it == installed.end() || (enabled && !it->second.revoked.empty())) return false;
	return Store(paths.store).set_enabled(id, enabled);
}

std::map<std::string, std::string> installed_versions(const MarketPaths& paths, bool index_only) {
	std::map<std::string, std::string> out;
	for (const auto& [id, i] : installed_plugins(paths))
		if (!index_only || i.source == "index") out[id] = i.version;
	return out;
}

std::vector<Revoked> apply_kill_switch(const Index& index, const MarketPaths& paths) {
	const std::lock_guard<std::mutex> lock(revoked_mutex());
	std::vector<Revoked> out;
	Store store(paths.store);
	RevokedMap revoked = read_revoked(paths);
	bool changed = false;
	// lifted: the index no longer revokes it (or that version is gone)
	for (auto it = revoked.begin(); it != revoked.end();) {
		const auto s = store.state().find(it->first);
		const bool same = s != store.state().end() && s->second.version == it->second.version;
		if (same && index.revoked_reason(it->first, it->second.version)) {
			++it;
			continue;
		}
		if (same && it->second.was_enabled) store.set_enabled(it->first, true);
		it = revoked.erase(it);
		changed = true;
	}
	for (const Revoked& r : revoked_installed(index, installed_versions(paths, false))) {
		const bool enabled = store.state().at(r.id).enabled;
		const bool known = revoked.count(r.id) > 0;
		if (known && !enabled) continue;
		if (enabled && !store.set_enabled(r.id, false)) continue;
		if (!known) {
			revoked[r.id] = { r.version, r.reason, enabled };
			changed = true;
		}
		out.push_back(r);
	}
	if (changed) write_revoked(paths, revoked);
	return out;
}

} // namespace ed::plugins
