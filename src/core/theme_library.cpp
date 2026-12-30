#include "core/theme_library.hpp"

#include "core/appearance.hpp"
#include "core/assets.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/theme_xml.hpp"

#include <Raven.h>

#include <algorithm>
#include <ctime>

namespace ed::themes {

namespace {

std::vector<Info> g_all;

// the macOS-style originals first, in this order
const char* const kFirst[] = { "cupertino_light.xml", "midnight_cupertino.xml", "obsidian_glass.xml", "dracula.xml", "gruvbox_dark.xml", "handmade_hero.xml" };

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string attribute(std::string_view xml, std::string_view name) {
	const std::string key = std::string(name) + "=\"";
	const size_t theme = xml.find("<Theme");
	if (theme == std::string_view::npos) return {};
	const size_t at = xml.find(key, theme);
	if (at == std::string_view::npos) return {};
	const size_t end = xml.find('"', at + key.size());
	return end == std::string_view::npos ? std::string() : std::string(xml.substr(at + key.size(), end - at - key.size()));
}

// "converted from the VS Code theme “X” by enkia (MIT License, https://...)": the author, license, source
void origin_from_comment(std::string_view xml, Info& info) {
	const size_t open = xml.find("<!--");
	const size_t close = open == std::string_view::npos ? open : xml.find("-->", open);
	if (close == std::string_view::npos) return;
	const std::string_view c = xml.substr(open, close - open);
	if (c.find("VS Code theme") == std::string_view::npos) return;
	const size_t by = c.find(" by ");
	const size_t paren = by == std::string_view::npos ? by : c.find(" (", by);
	if (by != std::string_view::npos) info.author = std::string(c.substr(by + 4, (paren == std::string_view::npos ? c.find(':', by) : paren) - by - 4));
	if (paren != std::string_view::npos) {
		const size_t end = c.find(')', paren);
		const std::string_view inside = c.substr(paren + 2, end == std::string_view::npos ? std::string_view::npos : end - paren - 2);
		const size_t lic = inside.find(" License");
		if (lic != std::string_view::npos) info.license = std::string(inside.substr(0, lic));
		if (const size_t comma = inside.find(", "); comma != std::string_view::npos) info.source = std::string(inside.substr(comma + 2));
	}
}

bool load_file(const fs::path& path, bool user, std::vector<Info>& out) {
	std::string xml;
	if (user ? !files::read(path, xml) : !assets::read(path, xml)) return false;
	RAccessibilitySettings system{};
	Raccessibility_get_system_settings(&system);
	const bool solid = appearance::reduce_transparency() || system.high_contrast;
	std::string strong = solid ? theme_xml::opaque(xml) : std::string();
	if (system.high_contrast) strong = theme_xml::more_contrast(std::move(strong));
	const char* name = strong.empty() ? Rtheme_load(files::generic(path).c_str()) : Rtheme_load_from_memory(strong.data(), strong.size());
	if (!name || !*name) return false;
	Info info;
	info.name = name;
	info.title = title_from_xml(xml);
	if (info.title.empty()) info.title = info.name;
	info.file = path;
	info.dark = dark_from_xml(xml);
	info.user = user;
	origin_from_comment(xml, info);
	if (user) {
		std::string side;
		fs::path sidecar = path;
		sidecar.replace_extension(".json");
		if (files::read(sidecar, side)) {
			if (const auto j = Json::parse(side)) {
				if (const std::string t = (*j)["title"].as_string(); !t.empty()) info.title = t;
				info.author = (*j)["author"].as_string();
				info.license = (*j)["license"].as_string();
				info.source = (*j)["source"].as_string();
				info.extension = (*j)["extension"].as_string();
				info.version = (*j)["version"].as_string();
				info.label = (*j)["label"].as_string();
			}
		}
	}
	// a later file of the same name replaces the earlier (Raven keeps the last)
	out.erase(std::remove_if(out.begin(), out.end(), [&](const Info& i) { return i.name == info.name; }), out.end());
	out.push_back(std::move(info));
	return true;
}

} // namespace

std::string title_from_xml(std::string_view xml) {
	const size_t open = xml.find("<!--");
	if (open == std::string_view::npos) return {};
	size_t start = open + 4;
	while (start < xml.size() && xml[start] == ' ') ++start;
	const size_t colon = xml.find(':', start), end = xml.find("-->", start), line = xml.find('\n', start);
	if (colon == std::string_view::npos || colon > end || colon > line) return {};
	return std::string(xml.substr(start, colon - start));
}

std::string name_from_xml(std::string_view xml) { return attribute(xml, "Name"); }
bool dark_from_xml(std::string_view xml) { return attribute(xml, "Dark") != "false"; }

fs::path user_dir() { return files::config_dir() / "themes"; }

bool load_all(const fs::path& ui_dir) {
	std::vector<Info> all;
	const fs::path folder = ui_dir / "themes";
	for (const char* file : kFirst) load_file(folder / file, false, all);
	const size_t originals = all.size();
	std::vector<Info> bundled;
	for (const fs::path& path : assets::list(folder, ".xml")) {
		const std::string file = files::name_of(files::generic(path));
		if (std::any_of(std::begin(kFirst), std::end(kFirst), [&](const char* f) { return file == f; })) continue;
		load_file(path, false, bundled);
	}
	std::sort(bundled.begin(), bundled.end(), [](const Info& a, const Info& b) { return lower(a.title) < lower(b.title); });
	std::vector<Info> user;
	std::error_code error;
	for (const auto& entry : fs::directory_iterator(user_dir(), error)) {
		if (entry.path().extension() == ".xml") load_file(entry.path(), true, user);
	}
	std::sort(user.begin(), user.end(), [](const Info& a, const Info& b) { return lower(a.title) < lower(b.title); });
	for (Info& i : bundled) all.push_back(std::move(i));
	for (Info& i : user) {
		all.erase(std::remove_if(all.begin(), all.end(), [&](const Info& a) { return a.name == i.name; }), all.end());
		all.push_back(std::move(i));
	}
	g_all = std::move(all);
	return originals > 0 || !g_all.empty();
}

const std::vector<Info>& all() { return g_all; }

const Info* find(std::string_view key) {
	for (const Info& i : g_all)
		if (i.name == key) return &i;
	const std::string k = lower(key);
	for (const Info& i : g_all)
		if (lower(i.title) == k || lower(i.name) == k) return &i;
	return nullptr;
}

std::string title_of(std::string_view name) {
	const Info* i = find(name);
	return i ? i->title : std::string();
}

std::optional<std::string> install(theme_xml::Palette palette, const Origin& origin, std::string* error) {
	// a bundled theme keeps its name: the installed one takes its publisher's
	if (const Info* same = find(palette.name); same && !same->user) {
		std::string suffix;
		bool start = true;
		for (char c : origin.author) {
			if (std::isalnum(static_cast<unsigned char>(c))) {
				suffix += start ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
				start = false;
			} else {
				start = true;
			}
		}
		palette.name += suffix.empty() ? "User" : suffix;
	}
	if (palette.generated.empty())
		palette.generated = "Installed by Odin (Settings \xE2\x80\xBA Appearance) from a VS Code theme: the macOS-style shapes of every theme, its colors.";
	const fs::path dir = user_dir();
	std::error_code ec;
	fs::create_directories(dir, ec);
	const fs::path xml_path = dir / (palette.name + ".xml");
	if (!files::write(xml_path, theme_xml::render(palette))) {
		if (error) *error = "cannot write " + files::generic(xml_path);
		return std::nullopt;
	}
	Json side = Json::object({ { "name", palette.name }, { "title", palette.title }, { "dark", palette.dark }, { "author", origin.author },
		{ "license", origin.license }, { "source", origin.source }, { "extension", origin.extension }, { "version", origin.version },
		{ "label", origin.label }, { "installed", static_cast<long long>(std::time(nullptr)) } });
	fs::path sidecar = xml_path;
	sidecar.replace_extension(".json");
	files::write(sidecar, side.dump());
	std::vector<Info> list = g_all;
	if (!load_file(xml_path, true, list)) {
		if (error) *error = "the converted theme did not load";
		return std::nullopt;
	}
	// the new one at the end of the user's themes
	g_all = std::move(list);
	return palette.name;
}

bool remove(std::string_view name) {
	const Info* i = find(name);
	if (!i || !i->user) return false;
	std::error_code ec;
	fs::path sidecar = i->file;
	sidecar.replace_extension(".json");
	const bool removed = fs::remove(i->file, ec);
	fs::remove(sidecar, ec);
	const std::string key(name);
	g_all.erase(std::remove_if(g_all.begin(), g_all.end(), [&](const Info& x) { return x.name == key; }), g_all.end());
	return removed;
}

std::optional<std::string> add_owned(const fs::path& xml_path, const std::string& owner, std::string* error) {
	std::string xml;
	if (!files::read(xml_path, xml)) {
		if (error) *error = "cannot read " + files::generic(xml_path);
		return std::nullopt;
	}
	const std::string name = name_from_xml(xml);
	if (name.empty()) {
		if (error) *error = files::generic(xml_path.filename()) + " is not an Odin theme (no Name=)";
		return std::nullopt;
	}
	// a theme of the editor's or of another plugin keeps its name: Raven would replace it
	if (const Info* same = find(name); same && same->name == name && same->owner != owner) {
		if (error) *error = "a theme named " + name + " exists already";
		return std::nullopt;
	}
	std::vector<Info> list = g_all;
	if (!load_file(xml_path, true, list)) {
		if (error) *error = files::generic(xml_path.filename()) + " did not load";
		return std::nullopt;
	}
	for (Info& i : list) {
		if (i.name == name) {
			i.owner = owner;
			i.user = false; // removed with its plugin, not from Settings
		}
	}
	g_all = std::move(list);
	return name;
}

std::vector<std::string> remove_owned(std::string_view owner) {
	std::vector<std::string> names;
	for (const Info& i : g_all)
		if (!owner.empty() && i.owner == owner) names.push_back(i.name);
	g_all.erase(std::remove_if(g_all.begin(), g_all.end(), [&](const Info& i) { return !owner.empty() && i.owner == owner; }), g_all.end());
	return names;
}

} // namespace ed::themes
