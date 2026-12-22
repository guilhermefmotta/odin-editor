#include "workspace/file_kind.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace ed {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return out;
}

// the colors: one per family, a darker shade on white, a lighter one on dark themes
constexpr uint32_t kBlueL = 0x2563EB, kBlueD = 0x60A5FA;
constexpr uint32_t kCyanL = 0x0891B2, kCyanD = 0x4DD0E1;
constexpr uint32_t kPurpleL = 0x7C3AED, kPurpleD = 0xB197FC;
constexpr uint32_t kOrangeL = 0xD9480F, kOrangeD = 0xFF922B;
constexpr uint32_t kRedL = 0xC2410C, kRedD = 0xFF8A65;
constexpr uint32_t kYellowL = 0xB7791F, kYellowD = 0xFCD34D;
constexpr uint32_t kGreenL = 0x15803D, kGreenD = 0x69DB7C;
constexpr uint32_t kPinkL = 0xC2255C, kPinkD = 0xF783AC;
constexpr uint32_t kTealL = 0x0F766E, kTealD = 0x63E6BE;
constexpr uint32_t kGrayL = 0x6B7280, kGrayD = 0x9CA3AF;

struct Entry {
	const char* key;
	const char* word;
	uint32_t light, dark;
};

constexpr Entry kNames[] = {
	{ "dockerfile", "\xF0\x9F\x90\xB3", kBlueL, kBlueD }, // 🐳
	{ "makefile", "mk", kGreenL, kGreenD },
	{ "cmakelists.txt", "cm", kGreenL, kGreenD },
	{ "go.mod", "mod", kCyanL, kCyanD },
	{ "go.sum", "sum", kGrayL, kGrayD },
	{ "pom.xml", "mvn", kRedL, kRedD },
	{ "build.gradle", "gr", kGreenL, kGreenD },
	{ "build.gradle.kts", "gr", kGreenL, kGreenD },
	{ "package.json", "npm", kRedL, kRedD },
	{ ".gitignore", "git", kOrangeL, kOrangeD },
	{ ".gitattributes", "git", kOrangeL, kOrangeD },
	{ ".env", "env", kYellowL, kYellowD },
	{ "license", "lic", kGrayL, kGrayD },
	{ "readme", "md", kGrayL, kGrayD },
};

constexpr Entry kExtensions[] = {
	{ "go", "go", kCyanL, kCyanD },
	{ "java", "java", kRedL, kRedD },
	{ "kt", "kt", kPurpleL, kPurpleD },
	{ "kts", "kt", kPurpleL, kPurpleD },
	{ "scala", "sc", kRedL, kRedD },
	{ "c", "c", kBlueL, kBlueD },
	{ "h", "h", kPurpleL, kPurpleD },
	{ "cpp", "cpp", kBlueL, kBlueD },
	{ "cc", "cpp", kBlueL, kBlueD },
	{ "cxx", "cpp", kBlueL, kBlueD },
	{ "hpp", "hpp", kPurpleL, kPurpleD },
	{ "hh", "hpp", kPurpleL, kPurpleD },
	{ "m", "m", kBlueL, kBlueD },
	{ "mm", "mm", kBlueL, kBlueD },
	{ "swift", "sw", kOrangeL, kOrangeD },
	{ "rs", "rs", kOrangeL, kOrangeD },
	{ "zig", "zig", kYellowL, kYellowD },
	{ "odin", "odin", kBlueL, kBlueD },
	{ "py", "py", kBlueL, kBlueD },
	{ "rb", "rb", kRedL, kRedD },
	{ "php", "php", kPurpleL, kPurpleD },
	{ "cs", "cs", kPurpleL, kPurpleD },
	{ "js", "js", kYellowL, kYellowD },
	{ "mjs", "js", kYellowL, kYellowD },
	{ "cjs", "js", kYellowL, kYellowD },
	{ "jsx", "jsx", kCyanL, kCyanD },
	{ "ts", "ts", kBlueL, kBlueD },
	{ "tsx", "tsx", kBlueL, kBlueD },
	{ "vue", "vue", kGreenL, kGreenD },
	{ "svelte", "sv", kOrangeL, kOrangeD },
	{ "html", "html", kOrangeL, kOrangeD },
	{ "htm", "html", kOrangeL, kOrangeD },
	{ "css", "css", kBlueL, kBlueD },
	{ "scss", "scss", kPinkL, kPinkD },
	{ "xml", "xml", kOrangeL, kOrangeD },
	{ "svg", "svg", kOrangeL, kOrangeD },
	{ "json", "{}", kYellowL, kYellowD },
	{ "jsonl", "{}", kYellowL, kYellowD },
	{ "yml", "yml", kPinkL, kPinkD },
	{ "yaml", "yml", kPinkL, kPinkD },
	{ "toml", "toml", kGrayL, kGrayD },
	{ "ini", "ini", kGrayL, kGrayD },
	{ "properties", "prop", kGrayL, kGrayD },
	{ "md", "md", kGrayL, kGrayD },
	{ "txt", "txt", kGrayL, kGrayD },
	{ "sh", "sh", kGreenL, kGreenD },
	{ "bash", "sh", kGreenL, kGreenD },
	{ "zsh", "sh", kGreenL, kGreenD },
	{ "ps1", "ps", kBlueL, kBlueD },
	{ "bat", "bat", kGreenL, kGreenD },
	{ "sql", "sql", kTealL, kTealD },
	{ "proto", "pb", kTealL, kTealD },
	{ "graphql", "gql", kPinkL, kPinkD },
	{ "cmake", "cm", kGreenL, kGreenD },
	{ "gradle", "gr", kGreenL, kGreenD },
	{ "lock", "lock", kGrayL, kGrayD },
	{ "sum", "sum", kGrayL, kGrayD },
	{ "mod", "mod", kCyanL, kCyanD },
	{ "png", "img", kGreenL, kGreenD },
	{ "jpg", "img", kGreenL, kGreenD },
	{ "jpeg", "img", kGreenL, kGreenD },
	{ "gif", "img", kGreenL, kGreenD },
	{ "webp", "img", kGreenL, kGreenD },
	{ "ico", "img", kGreenL, kGreenD },
	{ "pdf", "pdf", kRedL, kRedD },
	{ "csv", "csv", kGreenL, kGreenD },
	{ "tsv", "csv", kGreenL, kGreenD },
	// Office documents (attachments of a message, the Hub's deliverables): Word blue, Excel green, PowerPoint orange
	{ "docx", "doc", kBlueL, kBlueD },
	{ "doc", "doc", kBlueL, kBlueD },
	{ "odt", "doc", kBlueL, kBlueD },
	{ "rtf", "doc", kBlueL, kBlueD },
	{ "xlsx", "xls", kGreenL, kGreenD },
	{ "xlsm", "xls", kGreenL, kGreenD },
	{ "xls", "xls", kGreenL, kGreenD },
	{ "ods", "xls", kGreenL, kGreenD },
	{ "pptx", "ppt", kOrangeL, kOrangeD },
	{ "ppt", "ppt", kOrangeL, kOrangeD },
	{ "odp", "ppt", kOrangeL, kOrangeD },
	{ "log", "log", kGrayL, kGrayD },
	{ "patch", "diff", kOrangeL, kOrangeD },
	{ "diff", "diff", kOrangeL, kOrangeD },
	{ "ttf", "font", kGrayL, kGrayD },
	{ "otf", "font", kGrayL, kGrayD },
	{ "zip", "zip", kGrayL, kGrayD },
	{ "jar", "jar", kRedL, kRedD },
	{ "exe", "exe", kGrayL, kGrayD },
	{ "spv", "spv", kGrayL, kGrayD },
	{ "glsl", "glsl", kPurpleL, kPurpleD },
	{ "lua", "lua", kBlueL, kBlueD },
};

} // namespace

FileKind file_kind(std::string_view name) {
	const std::string n = lower(name);
	for (const Entry& e : kNames) {
		if (n == e.key || (std::string_view(e.key) == "readme" && n.starts_with("readme")) ||
			(std::string_view(e.key) == "license" && n.starts_with("license")) ||
			(std::string_view(e.key) == "dockerfile" && (n.starts_with("dockerfile") || n.ends_with(".dockerfile"))))
			return { e.word, e.light, e.dark };
	}
	if (n.starts_with("docker-compose") || n.starts_with("compose.")) return { "\xF0\x9F\x90\xB3", kBlueL, kBlueD };
	const size_t dot = n.rfind('.');
	if (dot == std::string::npos || dot + 1 >= n.size()) return {};
	const std::string_view ext = std::string_view(n).substr(dot + 1);
	for (const Entry& e : kExtensions) {
		if (ext == e.key) return { e.word, e.light, e.dark };
	}
	return {};
}

} // namespace ed
