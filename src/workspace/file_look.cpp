#include "workspace/file_look.hpp"

#include <cctype>
#include <string>

namespace ed {

namespace {

// Obsidian Glass
constexpr uint32_t kAmber = 0xFBBF24, kGreen = 0x34D399, kSky = 0x38BDF8, kViolet = 0xA78BFA, kIcon = 0x8B93A7, kDoc = 0x60A5FA,
				   kShader = 0xC4B5FD, kImage = 0x5EEAD4, kMain = 0x93C5FD;

std::string lower(std::string_view text) {
	std::string out(text);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

} // namespace

FileLook file_look(std::string_view name, bool is_dir, bool open) {
	const std::string n = lower(name);
	if (is_dir) {
		static const char* const kPackages[] = { "deps", "vendor", "third_party", "node_modules", ".venv", "venv", "packages", "external" };
		for (const char* p : kPackages) {
			if (n == p) return { "package", kGreen };
		}
		return { open ? "folder_open" : "folder", kIcon };
	}
	// by the whole name first
	struct Named {
		const char* name;
		FileLook look;
	};
	static const Named kNames[] = {
		{ "main.go", { "play_circle", kMain } }, { "main.odin", { "play_circle", kMain } }, { "main.rs", { "play_circle", kMain } },
		{ "main.c", { "play_circle", kMain } }, { "main.cpp", { "play_circle", kMain } }, { "main.java", { "play_circle", kMain } },
		{ "main.kt", { "play_circle", kMain } }, { "main.py", { "play_circle", kMain } }, { "__main__.py", { "play_circle", kMain } },
		{ "index.ts", { "play_circle", kMain } }, { "index.js", { "play_circle", kMain } }, { "main.ts", { "play_circle", kMain } },
		{ "application.java", { "play_circle", kMain } }, { "program.cs", { "play_circle", kMain } },
		{ "makefile", { "terminal", kGreen } }, { "dockerfile", { "package", kSky } }, { "pom.xml", { "gear", kAmber } },
		{ "build.gradle", { "gear", kAmber } }, { "build.gradle.kts", { "gear", kAmber } }, { "go.mod", { "gear", kAmber } },
		{ "go.sum", { "gear", kIcon } }, { "cargo.toml", { "gear", kAmber } }, { "package.json", { "gear", kAmber } },
		{ "cmakelists.txt", { "gear", kAmber } }, { "license", { "doc", kDoc } }, { ".gitignore", { "gear", kIcon } },
		{ ".editorconfig", { "gear", kIcon } }, { "docker-compose.yml", { "package", kSky } }, { "compose.yaml", { "package", kSky } },
	};
	for (const Named& x : kNames) {
		if (n == x.name) return x.look;
	}
	if (n.starts_with(".env")) return { "gear", kAmber };
	// tests
	if (n.ends_with("_test.go") || n.ends_with("test.java") || n.ends_with("tests.java") || n.ends_with("it.java") ||
		n.find(".spec.") != std::string::npos || n.find(".test.") != std::string::npos || n.starts_with("test_"))
		return { "flask", kViolet };
	const size_t dot = n.rfind('.');
	const std::string ext = dot == std::string::npos ? std::string() : n.substr(dot + 1);
	struct Ext {
		const char* ext;
		FileLook look;
	};
	static const Ext kExts[] = {
		{ "toml", { "gear", kAmber } }, { "yaml", { "gear", kAmber } }, { "yml", { "gear", kAmber } }, { "json", { "gear", kAmber } },
		{ "ini", { "gear", kAmber } }, { "properties", { "gear", kAmber } }, { "cfg", { "gear", kAmber } }, { "conf", { "gear", kAmber } },
		{ "xml", { "gear", kAmber } }, { "env", { "gear", kAmber } }, { "lock", { "gear", kIcon } },
		{ "bat", { "terminal", kGreen } }, { "cmd", { "terminal", kGreen } }, { "ps1", { "terminal", kGreen } }, { "sh", { "terminal", kGreen } },
		{ "bash", { "terminal", kGreen } }, { "zsh", { "terminal", kGreen } }, { "fish", { "terminal", kGreen } },
		{ "md", { "doc", kDoc } }, { "txt", { "doc", kDoc } }, { "rst", { "doc", kDoc } }, { "adoc", { "doc", kDoc } }, { "pdf", { "doc", kDoc } },
		{ "frag", { "grid", kShader } }, { "vert", { "grid", kShader } }, { "glsl", { "grid", kShader } }, { "hlsl", { "grid", kShader } },
		{ "wgsl", { "grid", kShader } }, { "comp", { "grid", kShader } }, { "geom", { "grid", kShader } }, { "metal", { "grid", kShader } },
		{ "shader", { "grid", kShader } },
		{ "png", { "image", kImage } }, { "jpg", { "image", kImage } }, { "jpeg", { "image", kImage } }, { "gif", { "image", kImage } },
		{ "svg", { "image", kImage } }, { "webp", { "image", kImage } }, { "bmp", { "image", kImage } }, { "ico", { "image", kImage } },
		{ "ttf", { "file", kIcon } }, { "otf", { "file", kIcon } },
	};
	for (const Ext& x : kExts) {
		if (ext == x.ext) return x.look;
	}
	static const char* const kCode[] = { "c", "h", "cpp", "hpp", "cc", "cxx", "hh", "odin", "zig", "rs", "go", "py", "js", "jsx", "ts", "tsx",
		"java", "kt", "kts", "cs", "lua", "rb", "php", "swift", "dart", "scala", "svelte", "vue", "html", "css", "scss", "sql", "m", "mm" };
	for (const char* c : kCode) {
		if (ext == c) return { "code", kIcon };
	}
	return { "file", kIcon };
}

} // namespace ed
