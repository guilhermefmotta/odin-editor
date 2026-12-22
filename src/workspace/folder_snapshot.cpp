#include "workspace/folder_snapshot.hpp"

#include "core/files.hpp"
#include "core/path_key.hpp"
#include "workspace/workspace_list.hpp"

#include <algorithm>
#include <chrono>
#include <system_error>

namespace ed::wssnap {

namespace fs = std::filesystem;

namespace {
int64_t to_ms(fs::file_time_type t) {
	// milliseconds since 1970: file_clock::to_sys is missing from MSVC, so the offset between the clocks
	// (whole seconds, measured once) keeps the same file time giving the same number
	using namespace std::chrono;
	static const seconds offset = round<seconds>(system_clock::now().time_since_epoch() - fs::file_time_type::clock::now().time_since_epoch());
	return duration_cast<milliseconds>(t.time_since_epoch() + offset).count();
}
} // namespace

bool Look::ready() const {
	std::lock_guard lock(mutex_);
	return ready_;
}

bool Look::wait_for(int ms) const {
	std::unique_lock lock(mutex_);
	return done_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return ready_; });
}

void Look::set(Snapshot snapshot) {
	{
		std::lock_guard lock(mutex_);
		snapshot_ = std::move(snapshot);
		ready_ = true;
	}
	done_.notify_all();
}

const Snapshot& Look::snapshot() const {
	std::lock_guard lock(mutex_);
	return snapshot_; // set once, before ready_: never written again
}

std::shared_ptr<Look> Looks::find(const std::string& key, int64_t from_ms, int64_t to_ms, bool ready_only) {
	std::lock_guard lock(mutex_);
	const auto it = by_key_.find(key);
	if (it == by_key_.end()) return nullptr;
	std::shared_ptr<Look> best;
	for (const auto& l : it->second)
		if (l->begun_ms() >= from_ms && l->begun_ms() <= to_ms && (!ready_only || l->ready()) && (!best || l->begun_ms() > best->begun_ms())) best = l;
	return best;
}

void Looks::add(const std::string& key, std::shared_ptr<Look> look, int64_t now_ms) {
	std::lock_guard lock(mutex_);
	for (auto it = by_key_.begin(); it != by_key_.end();) {
		std::erase_if(it->second, [&](const std::shared_ptr<Look>& l) { return now_ms - l->begun_ms() > kKeepMs; });
		it = it->second.empty() ? by_key_.erase(it) : std::next(it);
	}
	if (look) by_key_[key].push_back(std::move(look));
}

void Looks::ended(const std::string& key, int64_t end_ms) {
	std::lock_guard lock(mutex_);
	int64_t& e = ends_[key];
	e = std::max(e, end_ms);
}

int64_t Looks::last_end(const std::string& key) const {
	std::lock_guard lock(mutex_);
	const auto it = ends_.find(key);
	return it == ends_.end() ? 0 : it->second;
}

size_t Looks::size() const {
	std::lock_guard lock(mutex_);
	size_t n = 0;
	for (const auto& [key, list] : by_key_) n += list.size();
	return n;
}

std::string look_key(const std::vector<std::string>& folders, const std::vector<std::string>& skip_roots) {
	std::vector<std::string> f = folders, r = skip_roots;
	for (std::string& x : f) x = pathkey::key(x);
	for (std::string& x : r) x = pathkey::key(x);
	std::sort(f.begin(), f.end());
	std::sort(r.begin(), r.end());
	std::string out;
	for (const std::string& x : f) out += x + "\n";
	out += "-\n";
	for (const std::string& x : r) out += x + "\n";
	return out;
}

int64_t mtime_ms(const fs::path& path, uintmax_t* size) {
	std::error_code error;
	const auto t = fs::last_write_time(path, error);
	if (error) return -1;
	if (size) {
		*size = fs::is_regular_file(path, error) ? fs::file_size(path, error) : 0;
		if (error) *size = 0;
	}
	return to_ms(t);
}

Snapshot take(const std::vector<std::string>& folders, const std::vector<std::string>& skip_roots,
	const std::function<bool(std::string_view)>& skip_dir, size_t max_files) {
	Snapshot out;
	auto skipped_root = [&](const std::string& path) {
		return std::any_of(skip_roots.begin(), skip_roots.end(), [&](const std::string& r) { return wslist::path_in(r, path); });
	};
	std::vector<std::string> seen_folders;
	for (const std::string& folder : folders) {
		if (folder.empty() || skipped_root(folder)) continue;
		// a folder inside another one given: looked at once
		if (std::any_of(seen_folders.begin(), seen_folders.end(), [&](const std::string& f) { return wslist::path_in(f, folder); })) continue;
		seen_folders.push_back(folder);
		std::error_code error;
		fs::recursive_directory_iterator it(fs::path(folder), fs::directory_options::skip_permission_denied, error), end;
		for (; !error && it != end; it.increment(error)) {
			std::error_code e;
			const fs::directory_entry& entry = *it;
			if (entry.is_symlink(e)) {
				it.disable_recursion_pending(); // a link is not followed (a loop, another tree)
				continue;
			}
			const std::string path = wslist::normal(files::generic(entry.path()));
			if (entry.is_directory(e)) {
				if ((skip_dir && skip_dir(entry.path().filename().string())) || skipped_root(path)) it.disable_recursion_pending();
				continue;
			}
			if (!entry.is_regular_file(e)) continue;
			if (out.files.size() >= max_files) {
				out.complete = false;
				return out;
			}
			// one stat (refresh caches it all where the library can: libc++, MSVC's listing already has it)
#if defined(_WIN32)
			const fs::directory_entry& fresh = entry; // the listing's own data (FindNextFile has time and size)
#else
			fs::directory_entry fresh = entry;
			fresh.refresh(e);
			if (e) continue; // gone meanwhile
#endif
			const auto t = fresh.last_write_time(e);
			if (e) continue;
			const uintmax_t size = fresh.file_size(e);
			out.files[path] = { to_ms(t), e ? 0 : size };
		}
		if (error) out.complete = false;
	}
	return out;
}

std::vector<Found> compare(const Snapshot& before, const Snapshot& after, int64_t since_ms) {
	std::vector<Found> out;
	for (const auto& [path, now] : after.files) {
		const auto it = before.files.find(path);
		if (it == before.files.end()) {
			if (before.complete) out.push_back({ path, Change::Added });
			else if (now.mtime >= since_ms) out.push_back({ path, Change::Changed }); // past the first look's cut: it may have been there
			continue;
		}
		if (!(it->second == now) || now.mtime >= since_ms) out.push_back({ path, Change::Changed });
	}
	if (after.complete)
		for (const auto& [path, was] : before.files)
			if (!after.files.count(path)) out.push_back({ path, Change::Deleted });
	std::sort(out.begin(), out.end(), [](const Found& a, const Found& b) { return a.path < b.path; });
	return out;
}

} // namespace ed::wssnap
