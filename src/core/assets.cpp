#include "core/assets.hpp"

#include "core/files.hpp"

#include <Raven.h>

#include <unordered_map>

namespace ed::assets {

namespace {

fs::path g_root;
// generic absolute path -> file
std::unordered_map<std::string, const EmbeddedFile*> g_files;

const EmbeddedFile* find(const fs::path& path) {
	if (g_files.empty()) return nullptr;
	const auto it = g_files.find(files::generic(path.lexically_normal()));
	return it == g_files.end() ? nullptr : it->second;
}

} // namespace

void mount(const fs::path& root) {
	g_root = root.lexically_normal();
	g_files.clear();
	for (size_t i = 0; i < generated::kFileCount; ++i) {
		const EmbeddedFile& file = generated::kFiles[i];
		const std::string path = files::generic(g_root / fs::path(file.path));
		g_files[path] = &file;
		// the bytes are static: Raven keeps a pointer (copy = false)
		Rfile_register_memory(path.c_str(), file.data, file.size, R_FALSE);
	}
}

bool mounted() { return !g_files.empty(); }

bool read(const fs::path& path, std::string& out) {
	if (const EmbeddedFile* file = find(path)) {
		out.assign(reinterpret_cast<const char*>(file->data), file->size);
		return true;
	}
	return files::read(path, out);
}

bool exists(const fs::path& path) {
	if (find(path)) return true;
	std::error_code error;
	return fs::exists(path, error);
}

std::vector<fs::path> list(const fs::path& folder, const std::string& extension) {
	std::vector<fs::path> out;
	if (mounted()) {
		const std::string prefix = files::generic(folder.lexically_normal()) + "/";
		for (const auto& [path, file] : g_files) {
			if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) continue;
			if (path.find('/', prefix.size()) != std::string::npos) continue; // not in a subfolder
			if (fs::path(path).extension() == extension) out.emplace_back(path);
		}
		if (!out.empty()) return out;
	}
	for (const auto& entry : files::list(folder)) {
		if (entry.path().extension() == extension) out.push_back(entry.path());
	}
	return out;
}

} // namespace ed::assets
