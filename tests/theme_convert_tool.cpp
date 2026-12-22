// odin-theme-convert: a VS Code color theme (a .json / .tmTheme, or a theme inside a .vsix) -> the
// editor's palette as JSON (what scripts/gen_themes.py renders: scripts/vscode_themes.json), or the
// theme XML itself (--xml). The same converter as Settings › Appearance (src/core/vscode_theme).
//
//   odin-theme-convert ext.vsix --list                 the extension: name, publisher, license, themes
//   odin-theme-convert ext.vsix --label "Tokyo Night"  one of its themes -> palette JSON
//   odin-theme-convert theme.json --title T --author A --license MIT --source URL [--name N] [--xml]
#include "core/json.hpp"
#include "core/theme_xml.hpp"
#include "core/vscode_theme.hpp"
#include "core/zip_read.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstring>
#include <string>

using namespace ed;
namespace fs = std::filesystem;

namespace {
bool read_file(const fs::path& path, std::string& out) {
	std::ifstream in(path, std::ios::binary);
	if (!in) return false;
	std::ostringstream ss;
	ss << in.rdbuf();
	out = ss.str();
	return true;
}
} // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: odin-theme-convert <theme.json|.tmTheme|.vsix> [--list] [--label L] [--name N] [--title T] [--author A] [--license L] [--source S] [--xml]\n");
		return 2;
	}
	const fs::path input = argv[1];
	std::string label;
	bool list = false, xml = false;
	vscode_theme::Meta meta;
	for (int i = 2; i < argc; ++i) {
		const std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
		if (a == "--list") list = true;
		else if (a == "--xml") xml = true;
		else if (a == "--label") label = next();
		else if (a == "--name") meta.name = next();
		else if (a == "--title") meta.title = next();
		else if (a == "--author") meta.author = next();
		else if (a == "--license") meta.license = next();
		else if (a == "--source") meta.source = next();
	}
	std::string data;
	if (!read_file(input, data)) {
		std::fprintf(stderr, "cannot read %s\n", input.string().c_str());
		return 1;
	}
	std::string text, path;
	vscode_theme::Loader loader;
	zip::Archive archive;
	if (input.extension() == ".vsix" || input.extension() == ".zip") {
		if (!archive.open(data)) {
			std::fprintf(stderr, "not a zip: %s\n", input.string().c_str());
			return 1;
		}
		loader = [&archive](const std::string& p) { return archive.read("extension/" + p); };
		const auto pkg = loader("package.json");
		const auto nls = loader("package.nls.json");
		const auto ext = pkg ? vscode_theme::read_extension(*pkg, nls ? *nls : std::string()) : std::nullopt;
		if (!ext) {
			std::fprintf(stderr, "no extension/package.json in %s\n", input.string().c_str());
			return 1;
		}
		if (list) {
			Json j = Json::object({ { "name", ext->name }, { "displayName", ext->display_name }, { "publisher", ext->publisher },
				{ "version", ext->version }, { "license", ext->license }, { "repository", ext->repository } });
			Json themes = Json::array();
			for (const auto& t : ext->themes) themes.push(Json::object({ { "label", t.label }, { "uiTheme", t.ui_theme }, { "path", t.path } }));
			j.set("themes", std::move(themes));
			Json licenses = Json::array();
			for (const auto& e : archive.entries()) {
				std::string lower = e.name;
				for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (lower.starts_with("extension/licen")) licenses.push(Json(e.name));
			}
			j.set("license_files", std::move(licenses));
			std::printf("%s\n", j.dump().c_str());
			return 0;
		}
		const vscode_theme::Contributed* chosen = nullptr;
		for (const auto& t : ext->themes)
			if (label.empty() || t.label == label) {
				chosen = &t;
				break;
			}
		if (!chosen) {
			std::fprintf(stderr, "no theme \"%s\" in %s\n", label.c_str(), input.string().c_str());
			return 1;
		}
		const auto body = loader(chosen->path);
		if (!body) {
			std::fprintf(stderr, "missing %s\n", chosen->path.c_str());
			return 1;
		}
		text = *body;
		path = chosen->path;
		meta.ui_theme = chosen->ui_theme;
		if (meta.title.empty()) meta.title = chosen->label;
		if (meta.author.empty()) meta.author = ext->publisher;
		if (meta.license.empty()) meta.license = ext->license;
	} else {
		text = data;
		path = input.filename().generic_string();
		const fs::path dir = input.parent_path();
		loader = [dir](const std::string& p) -> std::optional<std::string> {
			std::string out;
			if (!read_file(dir / p, out)) return std::nullopt;
			return out;
		};
	}
	std::string error;
	const auto theme = vscode_theme::load(text, path, loader, &error);
	if (!theme) {
		std::fprintf(stderr, "%s\n", error.c_str());
		return 1;
	}
	const theme_xml::Palette palette = vscode_theme::convert(*theme, meta);
	std::printf("%s\n", xml ? theme_xml::render(palette).c_str() : theme_xml::to_json(palette).c_str());
	return 0;
}
