#include "plugins/plugin_store.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "core/zip_read.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <mutex>

namespace ed::plugins {

// ---------------------------------------------------------------------------
//  state.json
// ---------------------------------------------------------------------------

StateMap parse_state(std::string_view text) {
	StateMap out;
	const auto j = Json::parse(text);
	if (!j || !j->is_object()) return out;
	for (const auto& [id, v] : j->members()) {
		if (!v.is_object() || !valid_id(id)) continue;
		PluginState s;
		s.enabled = !v["enabled"].is_bool() || v["enabled"].as_bool();
		s.version = v["version"].as_string();
		for (const Json& p : v["granted"].items())
			if (p.is_string()) s.granted.push_back(p.as_string());
		s.source = v["source"].as_string();
		s.origin = v["origin"].as_string();
		out[id] = std::move(s);
	}
	return out;
}

std::string serialize_state(const StateMap& state) {
	std::string out = "{\n";
	bool first = true;
	for (const auto& [id, s] : state) {
		Json granted = Json::array();
		for (const std::string& p : s.granted) granted.push(Json(p));
		Json entry = Json::object({ { "enabled", s.enabled }, { "version", s.version }, { "granted", std::move(granted) }, { "source", s.source } });
		if (!s.origin.empty()) entry.set("origin", s.origin);
		out += std::format("{}  {}: {}", first ? "" : ",\n", Json::quote(id), entry.dump());
		first = false;
	}
	out += "\n}\n";
	return out;
}

// ---------------------------------------------------------------------------
//  zip
// ---------------------------------------------------------------------------

bool unpack_zip(std::string_view data, const fs::path& dir, std::string& error) {
	if (data.size() > kMaxPackageBytes) {
		error = std::format("the package is over {} MB", kMaxPackageBytes >> 20);
		return false;
	}
	zip::Archive archive;
	if (!archive.open(data)) {
		error = "not a plugin package (a .odinplugin is a zip)";
		return false;
	}
	if (archive.entries().size() > kMaxEntries) {
		error = "the package has too many files";
		return false;
	}
	size_t total = 0;
	std::error_code ec;
	for (const zip::Entry& e : archive.entries()) {
		std::string name = e.name;
		if (name.empty()) continue;
		const bool folder = name.back() == '/';
		while (!name.empty() && name.back() == '/') name.pop_back();
		if (name.empty()) continue;
		if (!safe_relative(name)) {
			error = std::format("the package has an unsafe path: {}", e.name);
			return false;
		}
		const fs::path target = dir / fs::path(name);
		if (folder) {
			fs::create_directories(target, ec);
			continue;
		}
		total += e.size;
		if (total > kMaxUnpackedBytes) {
			error = std::format("the package unpacks to more than {} MB", kMaxUnpackedBytes >> 20);
			return false;
		}
		const auto bytes = archive.read(e, kMaxUnpackedBytes);
		if (!bytes) {
			error = std::format("cannot read {} in the package", e.name);
			return false;
		}
		fs::create_directories(target.parent_path(), ec);
		if (!files::write(target, *bytes)) {
			error = "cannot write " + files::generic(target);
			return false;
		}
	}
	return true;
}

namespace {

uint32_t crc32(std::string_view data) {
	static const std::array<uint32_t, 256> table = [] {
		std::array<uint32_t, 256> t{};
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i;
			for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
		return t;
	}();
	uint32_t c = 0xFFFFFFFFu;
	for (unsigned char b : data) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

void put16(std::string& out, uint32_t v) {
	out += static_cast<char>(v & 0xFF);
	out += static_cast<char>((v >> 8) & 0xFF);
}
void put32(std::string& out, uint32_t v) {
	put16(out, v & 0xFFFF);
	put16(out, v >> 16);
}

void collect(const fs::path& dir, const fs::path& base, std::vector<std::pair<std::string, fs::path>>& out) {
	std::error_code ec;
	std::vector<fs::directory_entry> entries;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(*it);
	std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path() < b.path(); });
	for (const fs::directory_entry& e : entries) {
		const std::string name = e.path().filename().string();
		if (name == ".git" || name == ".DS_Store") continue;
		std::error_code e2;
		const fs::file_status st = e.symlink_status(e2);
		if (fs::is_directory(st)) collect(e.path(), base, out);
		else if (fs::is_regular_file(st)) out.emplace_back(files::generic(fs::relative(e.path(), base, e2)), e.path());
	}
}

} // namespace

std::string pack_zip(const fs::path& dir) {
	std::vector<std::pair<std::string, fs::path>> list;
	collect(dir, dir, list);
	std::string out, central;
	uint16_t count = 0;
	for (const auto& [name, path] : list) {
		std::string data;
		if (!files::read(path, data)) continue;
		const uint32_t crc = crc32(data);
		const uint32_t offset = static_cast<uint32_t>(out.size());
		put32(out, 0x04034b50);
		put16(out, 20);
		put16(out, 0x0800); // UTF-8 names
		put16(out, 0);      // stored
		put16(out, 0);
		put16(out, 0x21); // 1980-01-01
		put32(out, crc);
		put32(out, static_cast<uint32_t>(data.size()));
		put32(out, static_cast<uint32_t>(data.size()));
		put16(out, static_cast<uint32_t>(name.size()));
		put16(out, 0);
		out += name;
		out += data;
		put32(central, 0x02014b50);
		put16(central, 20);
		put16(central, 20);
		put16(central, 0x0800);
		put16(central, 0);
		put16(central, 0);
		put16(central, 0x21);
		put32(central, crc);
		put32(central, static_cast<uint32_t>(data.size()));
		put32(central, static_cast<uint32_t>(data.size()));
		put16(central, static_cast<uint32_t>(name.size()));
		put16(central, 0);
		put16(central, 0);
		put16(central, 0);
		put16(central, 0);
		put32(central, 0);
		put32(central, offset);
		central += name;
		++count;
	}
	const uint32_t central_at = static_cast<uint32_t>(out.size());
	out += central;
	put32(out, 0x06054b50);
	put16(out, 0);
	put16(out, 0);
	put16(out, count);
	put16(out, count);
	put32(out, static_cast<uint32_t>(central.size()));
	put32(out, central_at);
	put16(out, 0);
	return out;
}

// ---------------------------------------------------------------------------
//  the store
// ---------------------------------------------------------------------------

namespace {
// one change of a store at a time in this process: the marketplace has a Store of its own on a worker,
// and recover() must not see the other one between commit()'s two renames
std::mutex& store_mutex() {
	static std::mutex m;
	return m;
}
} // namespace

Store::Store(fs::path root) : root_(std::move(root)) {
	const std::lock_guard<std::mutex> lock(store_mutex());
	reload();
	recover();
}

void Store::recover() {
	std::error_code ec;
	for (auto& [id, s] : state_) {
		const fs::path target = dir_of(id);
		if (fs::exists(target, ec)) continue; // in place (a leftover beside it goes with the next update)
		// stopped between commit()'s two renames: the old version is aside, the new one is complete
		for (const char* suffix : { ".old", ".new" }) {
			fs::path aside = target;
			aside += suffix;
			if (!fs::is_regular_file(aside / kManifestFile, ec)) continue;
			std::error_code moved;
			fs::rename(aside, target, moved);
			if (!moved) break;
		}
	}
}

void Store::reload() {
	std::string text;
	state_ = files::read(state_file(), text) ? parse_state(text) : StateMap{};
}

bool Store::save() {
	std::error_code ec;
	fs::create_directories(root_, ec);
	return files::write(state_file(), serialize_state(state_));
}

const PluginState* Store::state_of(std::string_view id) const {
	const auto it = state_.find(std::string(id));
	return it == state_.end() ? nullptr : &it->second;
}

std::optional<Installed> Store::installed(std::string_view id) const {
	const PluginState* s = state_of(id);
	if (!s) return std::nullopt;
	Installed out;
	out.state = *s;
	out.dir = dir_of(id);
	std::string text;
	if (!files::read(out.dir / kManifestFile, text)) {
		out.error = "its folder or its manifest is missing";
		out.manifest.id = std::string(id);
		out.manifest.name = std::string(id);
		out.state.enabled = false;
		return out;
	}
	ParseResult r = parse_manifest(text);
	if (!r.ok() || r.manifest->id != id) {
		out.error = r.ok() ? std::format("its manifest says it is {}", r.manifest->id) : r.errors.front();
		out.manifest.id = std::string(id);
		out.manifest.name = std::string(id);
		out.state.enabled = false;
		return out;
	}
	out.manifest = std::move(*r.manifest);
	return out;
}

std::vector<Installed> Store::list() const {
	std::vector<Installed> out;
	for (const auto& [id, s] : state_) {
		if (auto i = installed(id)) out.push_back(std::move(*i));
	}
	std::sort(out.begin(), out.end(), [](const Installed& a, const Installed& b) {
		std::string x = a.manifest.name, y = b.manifest.name;
		for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		for (char& c : y) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return x != y ? x < y : a.manifest.id < b.manifest.id;
	});
	return out;
}

fs::path Store::new_staging() {
	static std::atomic<unsigned> counter{ 0 };
	const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
	const fs::path dir = root_ / ".staging" / std::format("{:x}-{}", static_cast<unsigned long long>(now), ++counter);
	std::error_code ec;
	fs::remove_all(dir, ec);
	fs::create_directories(dir, ec);
	return dir;
}

namespace {

// the programs of the package the manifest runs ("bin/server"): executable, a zip does not say it
void mark_programs(const Manifest& m, const fs::path& dir) {
	auto mark = [&](std::string_view command) {
		if (command.starts_with("${plugin}/")) command.remove_prefix(10);
		else if (command.find('/') == std::string_view::npos) return; // a program of the PATH
		if (!safe_relative(command)) return;
		const fs::path file = dir / fs::path(std::string(command));
		std::error_code ec;
		if (!fs::is_regular_file(fs::symlink_status(file, ec))) return;
		fs::permissions(file, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
	};
	for (const auto& [platform, file] : m.native) mark("${plugin}/" + file);
	for (const auto& s : m.contributes.lsp) mark(s.command);
	for (const auto& d : m.contributes.dap) mark(d.command);
	for (const auto& e : m.contributes.engines) mark(e.command);
	for (const auto& s : m.contributes.mcp) mark(s.command);
	for (const auto& r : m.contributes.run) mark(std::string_view(r.command).substr(0, r.command.find(' ')));
}

} // namespace

std::optional<Staged> Store::read_staged(const fs::path& staging, std::string& error) {
	// the manifest at the root, or in the archive's one top folder ("acme.tools-1.0.0/odin-plugin.toml")
	fs::path dir = staging;
	std::error_code ec;
	if (!fs::is_regular_file(dir / kManifestFile, ec)) {
		std::vector<fs::path> children;
		for (fs::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->path().filename().string().starts_with("__MACOSX")) continue;
			children.push_back(it->path());
		}
		if (children.size() == 1 && fs::is_directory(children.front(), ec) && fs::is_regular_file(children.front() / kManifestFile, ec)) dir = children.front();
		else {
			error = std::format("no {} in the package", kManifestFile);
			return std::nullopt;
		}
	}
	std::string text;
	if (!files::read(dir / kManifestFile, text)) {
		error = std::format("cannot read {}", kManifestFile);
		return std::nullopt;
	}
	ParseResult r = parse_manifest(text);
	if (!r.ok()) {
		error = r.errors.front();
		if (r.errors.size() > 1) error += std::format(" (and {} more)", r.errors.size() - 1);
		return std::nullopt;
	}
	mark_programs(*r.manifest, dir);
	Staged s;
	s.manifest = std::move(*r.manifest);
	s.dir = dir;
	s.staging = staging;
	s.warnings = std::move(r.warnings);
	return s;
}

namespace {

// a plugin folder copied (its regular files and folders; links and .git left out)
bool copy_tree(const fs::path& from, const fs::path& to, size_t& total, std::string& error) {
	std::error_code ec;
	fs::create_directories(to, ec);
	for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string name = it->path().filename().string();
		if (name == ".git" || name == ".DS_Store") continue;
		std::error_code e2;
		const fs::file_status st = it->symlink_status(e2);
		if (fs::is_directory(st)) {
			if (!copy_tree(it->path(), to / it->path().filename(), total, error)) return false;
		} else if (fs::is_regular_file(st)) {
			total += static_cast<size_t>(fs::file_size(it->path(), e2));
			if (total > kMaxUnpackedBytes) {
				error = std::format("the plugin folder is over {} MB", kMaxUnpackedBytes >> 20);
				return false;
			}
			fs::copy_file(it->path(), to / it->path().filename(), fs::copy_options::overwrite_existing, e2);
			if (e2) {
				error = "cannot copy " + files::generic(it->path()) + ": " + e2.message();
				return false;
			}
		}
	}
	if (ec) {
		error = "cannot read " + files::generic(from);
		return false;
	}
	return true;
}

} // namespace

bool copy_folder(const fs::path& from, const fs::path& to, std::string& error) {
	size_t total = 0;
	return copy_tree(from, to, total, error);
}

std::optional<Staged> Store::stage_path(const fs::path& path, std::string& error) {
	std::error_code ec;
	if (fs::is_directory(path, ec)) {
		const fs::path staging = new_staging();
		size_t total = 0;
		if (!copy_tree(path, staging, total, error)) {
			fs::remove_all(staging, ec);
			return std::nullopt;
		}
		auto s = read_staged(staging, error);
		if (!s) fs::remove_all(staging, ec);
		return s;
	}
	if (!fs::is_regular_file(path, ec)) {
		error = "no such file: " + files::generic(path);
		return std::nullopt;
	}
	if (fs::file_size(path, ec) > kMaxPackageBytes) {
		error = std::format("the package is over {} MB", kMaxPackageBytes >> 20);
		return std::nullopt;
	}
	std::string data;
	if (!files::read(path, data)) {
		error = "cannot read " + files::generic(path);
		return std::nullopt;
	}
	return stage_bytes(data, error);
}

std::optional<Staged> Store::stage_bytes(std::string_view zip, std::string& error) {
	const fs::path staging = new_staging();
	std::error_code ec;
	if (!unpack_zip(zip, staging, error)) {
		fs::remove_all(staging, ec);
		return std::nullopt;
	}
	auto s = read_staged(staging, error);
	if (!s) fs::remove_all(staging, ec);
	return s;
}

void Store::discard(const Staged& staged) {
	std::error_code ec;
	if (!staged.staging.empty()) fs::remove_all(staged.staging, ec);
}

bool Store::commit(Staged staged, std::vector<std::string> granted, std::string source, std::string origin, std::string& error) {
	const std::lock_guard<std::mutex> lock(store_mutex());
	reload(); // another Odin window may have changed it
	const std::string id = staged.manifest.id;
	const fs::path target = dir_of(id);
	fs::path next = target;
	next += ".new";
	fs::path old = target;
	old += ".old";
	std::error_code ec;
	fs::remove_all(next, ec);
	fs::remove_all(old, ec);
	ec.clear();
	fs::rename(staged.dir, next, ec); // the staging folder is inside root_: the same disk
	if (ec) {
		ec.clear();
		size_t total = 0;
		if (!copy_tree(staged.dir, next, total, error)) {
			fs::remove_all(next, ec);
			discard(staged);
			return false;
		}
	}
	discard(staged);
	const bool had = fs::exists(target, ec);
	if (had) {
		fs::rename(target, old, ec);
		if (ec) {
			error = "cannot replace " + files::generic(target) + ": " + ec.message();
			fs::remove_all(next, ec);
			return false;
		}
	}
	fs::rename(next, target, ec);
	if (ec) {
		error = "cannot install into " + files::generic(target) + ": " + ec.message();
		std::error_code back;
		if (had) fs::rename(old, target, back); // the old version stays
		fs::remove_all(next, back);
		return false;
	}
	if (had) fs::remove_all(old, ec);
	PluginState s;
	if (const PluginState* before = state_of(id)) s.enabled = before->enabled;
	s.version = staged.manifest.version;
	s.granted = std::move(granted);
	s.source = std::move(source);
	s.origin = std::move(origin);
	state_[id] = std::move(s);
	if (!save()) {
		error = "cannot write " + files::generic(state_file());
		return false;
	}
	return true;
}

bool Store::set_enabled(std::string_view id, bool enabled) {
	const std::lock_guard<std::mutex> lock(store_mutex());
	reload();
	const auto it = state_.find(std::string(id));
	if (it == state_.end()) return false;
	if (it->second.enabled == enabled) return true;
	it->second.enabled = enabled;
	return save();
}

bool Store::uninstall(std::string_view id, std::string& error) {
	const std::lock_guard<std::mutex> lock(store_mutex());
	reload();
	const auto it = state_.find(std::string(id));
	if (it == state_.end()) {
		error = std::format("{} is not installed", id);
		return false;
	}
	std::error_code ec;
	const fs::path dir = dir_of(id);
	// renamed aside first: a folder in use (Windows) does not leave half a plugin
	fs::path gone = dir;
	gone += ".removed";
	fs::remove_all(gone, ec);
	ec.clear();
	fs::rename(dir, gone, ec);
	std::error_code probe;
	if (ec && fs::exists(dir, probe)) {
		error = "cannot remove " + files::generic(dir) + ": " + ec.message();
		return false;
	}
	fs::remove_all(gone, ec);
	state_.erase(it);
	if (!save()) {
		error = "cannot write " + files::generic(state_file());
		return false;
	}
	return true;
}

} // namespace ed::plugins
