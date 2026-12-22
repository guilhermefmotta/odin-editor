#include "session/attachments.hpp"

#include "core/files.hpp"
#include "core/png_encode.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <format>
#include <vector>

namespace ed::session {

std::string image_media_type(const fs::path& path) {
	std::string ext = path.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (ext == ".png") return "image/png";
	if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
	if (ext == ".gif") return "image/gif";
	if (ext == ".webp") return "image/webp";
	return {};
}

std::optional<ImageAttachment> image_from_file(const fs::path& path, std::string& error) {
	ImageAttachment image;
	image.media_type = image_media_type(path);
	image.name = path.filename().string();
	if (image.media_type.empty()) {
		error = std::format("{}: not an image the agent reads (png, jpg, gif, webp)", image.name);
		return std::nullopt;
	}
	std::error_code ec;
	const auto size = fs::file_size(path, ec);
	if (ec) {
		error = std::format("{}: cannot be read", image.name);
		return std::nullopt;
	}
	if (size > kMaxImageBytes) {
		error = std::format("{} is {:.1f} MB: the agent takes images up to 5 MB", image.name, static_cast<double>(size) / (1024.0 * 1024.0));
		return std::nullopt;
	}
	if (!files::read(path, image.data) || image.data.empty()) {
		error = std::format("{}: cannot be read", image.name);
		return std::nullopt;
	}
	return image;
}

namespace {

// half the size: each pixel the mean of 2 x 2
std::vector<unsigned char> halve(const unsigned char* src, int w, int h, int& nw, int& nh) {
	nw = std::max(1, w / 2);
	nh = std::max(1, h / 2);
	std::vector<unsigned char> out(static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4);
	for (int y = 0; y < nh; ++y) {
		for (int x = 0; x < nw; ++x) {
			for (int c = 0; c < 4; ++c) {
				int sum = 0;
				for (int dy = 0; dy < 2; ++dy) {
					for (int dx = 0; dx < 2; ++dx) {
						const int sx = std::min(w - 1, x * 2 + dx), sy = std::min(h - 1, y * 2 + dy);
						sum += src[(static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 4 + static_cast<size_t>(c)];
					}
				}
				out[(static_cast<size_t>(y) * static_cast<size_t>(nw) + static_cast<size_t>(x)) * 4 + static_cast<size_t>(c)] = static_cast<unsigned char>(sum / 4);
			}
		}
	}
	return out;
}

} // namespace

std::optional<ImageAttachment> image_from_rgba(const unsigned char* rgba, int width, int height, std::string name, std::string& error) {
	if (!rgba || width <= 0 || height <= 0) {
		error = "the clipboard has no image";
		return std::nullopt;
	}
	std::vector<unsigned char> smaller;
	const unsigned char* pixels = rgba;
	int w = width, h = height;
	for (int round = 0; round < 8; ++round) {
		if (w <= kMaxImageSide && h <= kMaxImageSide) {
			std::string png = encode_png(pixels, w, h);
			if (png.empty()) break;
			if (png.size() <= kMaxImageBytes) {
				ImageAttachment image;
				image.name = std::move(name);
				image.media_type = "image/png";
				image.data = std::move(png);
				image.width = w;
				image.height = h;
				return image;
			}
		}
		int nw = 0, nh = 0;
		std::vector<unsigned char> next = halve(pixels, w, h, nw, nh);
		smaller = std::move(next);
		pixels = smaller.data();
		w = nw;
		h = nh;
	}
	error = "the image could not be made small enough for the agent (5 MB)";
	return std::nullopt;
}

std::string mention_for(const fs::path& path, const fs::path& cwd) {
	std::string rel = cwd.empty() ? files::generic(path) : files::relative_to(path, cwd);
	if (rel.empty() || rel.starts_with("..")) rel = files::generic(path);
	// a remote file outside the session's folder: its path on that host (what Claude there reads)
	if (const std::string base = files::remote_base(rel); !base.empty()) rel = files::remote_canonical(rel).substr(base.size());
	std::error_code ec;
	if (fs::is_directory(path, ec) && !rel.ends_with('/')) rel += '/';
	if (rel.find(' ') != std::string::npos) rel = "\"" + rel + "\"";
	return "@" + rel + " ";
}

std::string base64(std::string_view bytes) {
	static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((bytes.size() + 2) / 3 * 4);
	auto byte = [&](size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(bytes[i])); };
	size_t i = 0;
	for (; i + 2 < bytes.size(); i += 3) {
		const unsigned v = (byte(i) << 16) | (byte(i + 1) << 8) | byte(i + 2);
		out += kTable[(v >> 18) & 63];
		out += kTable[(v >> 12) & 63];
		out += kTable[(v >> 6) & 63];
		out += kTable[v & 63];
	}
	if (i < bytes.size()) {
		unsigned v = byte(i) << 16;
		if (i + 1 < bytes.size()) v |= byte(i + 1) << 8;
		out += kTable[(v >> 18) & 63];
		out += kTable[(v >> 12) & 63];
		out += i + 1 < bytes.size() ? kTable[(v >> 6) & 63] : '=';
		out += '=';
	}
	return out;
}

Extent fit_extent(int width, int height, float max_w, float max_h) {
	if (width <= 0 || height <= 0) return { 0.0f, 0.0f };
	const float scale = std::min({ 1.0f, max_w / static_cast<float>(width), max_h / static_cast<float>(height) });
	return { static_cast<float>(width) * scale, static_cast<float>(height) * scale };
}

float thumbnail_width(int width, int height, float thumb_height) {
	if (width <= 0 || height <= 0) return std::round(thumb_height * 4.0f / 3.0f);
	const float aspect = std::clamp(static_cast<float>(width) / static_cast<float>(height), 0.4f, 3.0f) /* very long or tall: cut */;
	return std::round(thumb_height * aspect);
}

std::optional<std::string> base64_decode(std::string_view text) {
	auto value = [](char c) -> int {
		if (c >= 'A' && c <= 'Z') return c - 'A';
		if (c >= 'a' && c <= 'z') return c - 'a' + 26;
		if (c >= '0' && c <= '9') return c - '0' + 52;
		if (c == '+' || c == '-') return 62;
		if (c == '/' || c == '_') return 63;
		return -1;
	};
	std::string out;
	out.reserve(text.size() / 4 * 3);
	unsigned buffer = 0;
	int bits = 0;
	for (const char c : text) {
		if (c == '=') break;
		if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
		const int v = value(c);
		if (v < 0) return std::nullopt;
		buffer = (buffer << 6) | static_cast<unsigned>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += static_cast<char>((buffer >> bits) & 0xFFu);
		}
	}
	return out;
}

// ---------------------------------------------------------------------------
//  Files attached to a message
// ---------------------------------------------------------------------------

namespace {

std::string lower_extension(const fs::path& path) {
	std::string ext = path.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return ext;
}

struct KindRow {
	const char* ext;
	const char* mime;
	const char* kind;
	bool document;
};

constexpr KindRow kKinds[] = {
	{ ".csv", "text/csv", "CSV", true },
	{ ".tsv", "text/tab-separated-values", "TSV", true },
	{ ".pdf", "application/pdf", "PDF", true },
	{ ".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", "Word document", true },
	{ ".doc", "application/msword", "Word document", true },
	{ ".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", "Excel spreadsheet", true },
	{ ".xlsm", "application/vnd.ms-excel.sheet.macroEnabled.12", "Excel spreadsheet", true },
	{ ".xls", "application/vnd.ms-excel", "Excel spreadsheet", true },
	{ ".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation", "PowerPoint presentation", true },
	{ ".ppt", "application/vnd.ms-powerpoint", "PowerPoint presentation", true },
	{ ".odt", "application/vnd.oasis.opendocument.text", "OpenDocument text", true },
	{ ".ods", "application/vnd.oasis.opendocument.spreadsheet", "OpenDocument spreadsheet", true },
	{ ".odp", "application/vnd.oasis.opendocument.presentation", "OpenDocument presentation", true },
	{ ".rtf", "application/rtf", "RTF document", true },
	{ ".pages", "application/vnd.apple.pages", "Pages document", true },
	{ ".numbers", "application/vnd.apple.numbers", "Numbers spreadsheet", true },
	{ ".key", "application/vnd.apple.keynote", "Keynote presentation", true },
	{ ".png", "image/png", "PNG image", false },
	{ ".jpg", "image/jpeg", "JPEG image", false },
	{ ".jpeg", "image/jpeg", "JPEG image", false },
	{ ".gif", "image/gif", "GIF image", false },
	{ ".webp", "image/webp", "WebP image", false },
	{ ".svg", "image/svg+xml", "SVG image", false },
	{ ".txt", "text/plain", "text", false },
	{ ".log", "text/plain", "log", false },
	{ ".md", "text/markdown", "Markdown", false },
	{ ".json", "application/json", "JSON", false },
	{ ".jsonl", "application/jsonl", "JSON lines", false },
	{ ".xml", "application/xml", "XML", false },
	{ ".yaml", "application/yaml", "YAML", false },
	{ ".yml", "application/yaml", "YAML", false },
	{ ".html", "text/html", "HTML", false },
	{ ".htm", "text/html", "HTML", false },
	{ ".zip", "application/zip", "zip archive", false },
};

const KindRow* kind_row(const fs::path& path) {
	const std::string ext = lower_extension(path);
	for (const KindRow& k : kKinds)
		if (ext == k.ext) return &k;
	return nullptr;
}

// @/abs/path, @"/a b/c" when it has whitespace
std::string at_path(const std::string& path) {
	if (path.find_first_of(" \t") != std::string::npos) return "@\"" + path + "\"";
	return "@" + path;
}

// reads "@path" or "@\"path\"" at `at`; advances past it
bool read_at_path(std::string_view s, size_t& at, std::string& out) {
	if (at >= s.size() || s[at] != '@') return false;
	++at;
	if (at < s.size() && s[at] == '"') {
		const size_t end = s.find('"', at + 1);
		if (end == std::string_view::npos) return false;
		out = std::string(s.substr(at + 1, end - at - 1));
		at = end + 1;
		return true;
	}
	size_t end = at;
	while (end < s.size() && s[end] != ' ' && s[end] != '\t') ++end;
	out = std::string(s.substr(at, end - at));
	at = end;
	return !out.empty();
}

bool token_char_before(char c) { return c == ' ' || c == '\t' || c == '(' || c == '\n' || c == '"' || c == '\''; }
bool token_char_after(char c) {
	return c == ' ' || c == '\t' || c == '\n' || c == ',' || c == '.' || c == ';' || c == ':' || c == ')' || c == '!' || c == '?' || c == '"' || c == '\'';
}

} // namespace

std::string attachment_mime(const fs::path& path) {
	const KindRow* k = kind_row(path);
	return k ? k->mime : "application/octet-stream";
}

std::string attachment_kind(const fs::path& path) {
	if (const KindRow* k = kind_row(path)) return k->kind;
	std::string ext = lower_extension(path);
	if (ext.size() > 1) {
		ext = ext.substr(1);
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
		return ext + " file";
	}
	return "file";
}

bool is_document(const fs::path& path) {
	const KindRow* k = kind_row(path);
	return k && k->document;
}

std::string human_size(uint64_t bytes) {
	const double b = static_cast<double>(bytes);
	if (bytes < 1024) return std::format("{} B", bytes);
	if (b < 1024.0 * 1024.0) return std::format("{:.1f} KB", b / 1024.0);
	if (b < 1024.0 * 1024.0 * 1024.0) return std::format("{:.1f} MB", b / (1024.0 * 1024.0));
	return std::format("{:.1f} GB", b / (1024.0 * 1024.0 * 1024.0));
}

std::string token_name(std::string_view file_name) {
	std::string out;
	for (const char c : file_name) {
		if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
			if (!out.empty() && out.back() != '-') out += '-';
		} else if (c == '"' || c == '@') {
			continue;
		} else {
			out += c;
		}
	}
	return out.empty() ? std::string("file") : out;
}

std::string unique_token(const std::string& name, const std::vector<std::string>& taken) {
	auto used = [&](const std::string& n) { return std::find(taken.begin(), taken.end(), n) != taken.end(); };
	if (!used(name)) return name;
	const fs::path p(name);
	const std::string stem = p.stem().string(), ext = p.extension().string();
	for (int i = 2;; ++i) {
		std::string candidate = std::format("{}-{}{}", stem, i, ext);
		if (!used(candidate)) return candidate;
	}
}

std::vector<std::pair<int, int>> token_ranges(std::string_view line, const std::vector<std::string>& names) {
	std::vector<std::pair<int, int>> out;
	for (size_t at = line.find('@'); at != std::string_view::npos; at = line.find('@', at + 1)) {
		if (at > 0 && !token_char_before(line[at - 1])) continue;
		size_t best = 0;
		for (const std::string& n : names) {
			if (n.empty() || n.size() <= best || line.compare(at + 1, n.size(), n) != 0) continue;
			const size_t end = at + 1 + n.size();
			if (end < line.size() && !token_char_after(line[end])) continue;
			// "a.csv." at the end of a sentence: the token is "a.csv"
			best = n.size();
		}
		if (best > 0) out.emplace_back(static_cast<int>(at), static_cast<int>(at + 1 + best));
	}
	return out;
}

std::string attachments_trailer(const std::vector<FileAttachment>& files, const std::vector<ImageAttachment>& images) {
	std::string lines;
	int number = 0;
	for (const ImageAttachment& image : images) {
		if (image.data.empty()) continue; // a context block (src/browser): no picture
		++number;
		lines += std::format("- @{}: [image {}: {}] ({}, {})\n", token_name(image.name), number, image.name,
			attachment_kind(fs::path(image.name)) == "file" ? std::string("image") : attachment_kind(fs::path(image.name)), human_size(image.data.size()));
	}
	for (const FileAttachment& f : files) {
		lines += std::format("- @{}: {} ({}, {})", f.name, at_path(f.path), attachment_kind(fs::path(f.path)), human_size(f.size));
		if (!f.text_path.empty()) lines += "; its text, extracted: " + at_path(f.text_path);
		lines += '\n';
	}
	if (lines.empty()) return {};
	return "<attachments>\n" + lines + "</attachments>";
}

std::string with_attachments(const std::string& text, const std::vector<FileAttachment>& files, const std::vector<ImageAttachment>& images) {
	const std::string trailer = attachments_trailer(files, images);
	if (trailer.empty()) return text;
	return text.empty() ? trailer : text + "\n\n" + trailer;
}

std::optional<SplitMessage> split_attachments(std::string_view text) {
	static constexpr std::string_view kOpen = "<attachments>\n", kClose = "</attachments>";
	size_t open = text.rfind(kOpen);
	if (open == std::string_view::npos || (open > 0 && text[open - 1] != '\n')) return std::nullopt;
	const size_t close = text.find(kClose, open);
	if (close == std::string_view::npos) return std::nullopt;
	for (size_t i = close + kClose.size(); i < text.size(); ++i)
		if (!std::isspace(static_cast<unsigned char>(text[i]))) return std::nullopt;
	SplitMessage out;
	std::string_view body = text.substr(open + kOpen.size(), close - open - kOpen.size());
	while (!body.empty()) {
		const size_t nl = body.find('\n');
		std::string_view line = body.substr(0, nl);
		body = nl == std::string_view::npos ? std::string_view() : body.substr(nl + 1);
		if (!line.starts_with("- @")) continue;
		const size_t colon = line.find(": ");
		if (colon == std::string_view::npos) continue;
		AttachedFile f;
		f.name = std::string(line.substr(3, colon - 3));
		size_t at = colon + 2;
		if (line.compare(at, 7, "[image ") == 0) {
			f.image = std::atoi(std::string(line.substr(at + 7)).c_str());
			const size_t end = line.find(']', at);
			if (end == std::string_view::npos) continue;
			at = end + 1;
		} else if (!read_at_path(line, at, f.path)) {
			continue;
		}
		// " (kind, size)"
		if (line.compare(at, 2, " (") == 0) {
			const size_t end = line.find(')', at);
			if (end != std::string_view::npos) {
				const std::string_view inside = line.substr(at + 2, end - at - 2);
				const size_t comma = inside.rfind(", ");
				f.kind = std::string(comma == std::string_view::npos ? inside : inside.substr(0, comma));
				if (comma != std::string_view::npos) f.size = std::string(inside.substr(comma + 2));
				at = end + 1;
			}
		}
		static constexpr std::string_view kText = "; its text, extracted: ";
		if (line.compare(at, kText.size(), kText) == 0) {
			at += kText.size();
			read_at_path(line, at, f.text_path);
		}
		out.files.push_back(std::move(f));
	}
	std::string_view rest = text.substr(0, open);
	while (!rest.empty() && (rest.back() == '\n' || rest.back() == ' ')) rest.remove_suffix(1);
	out.text = std::string(rest);
	return out;
}

fs::path attachments_root() { return files::config_dir() / "attachments"; }

fs::path session_attachments_dir(const std::string& session_key) {
	std::string safe;
	for (const char c : session_key) safe += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '_';
	if (safe.empty()) safe = "session";
	return attachments_root() / safe;
}

std::string content_hash(std::string_view bytes) {
	uint64_t h = 1469598103934665603ull;
	for (const char c : bytes) {
		h ^= static_cast<unsigned char>(c);
		h *= 1099511628211ull;
	}
	return std::format("{:016x}", h);
}

bool in_reach(const fs::path& path, const fs::path& cwd, const std::vector<std::string>& dirs) {
	auto inside = [&](const fs::path& root) {
		if (root.empty()) return false;
		const std::string rel = files::relative_to(path, root);
		return !rel.empty() && !rel.starts_with("..") && !fs::path(rel).is_absolute() && rel.front() != '/';
	};
	if (inside(cwd)) return true;
	for (const std::string& d : dirs)
		if (inside(fs::path(d))) return true;
	return false;
}

std::string file_uri(const std::string& path) {
	std::string out = "file://";
	std::string p = path;
	std::replace(p.begin(), p.end(), '\\', '/');
	if (!p.starts_with("/")) out += '/'; // C:/x -> file:///C:/x
	static constexpr char kHex[] = "0123456789ABCDEF";
	for (const char ch : p) {
		const auto c = static_cast<unsigned char>(ch);
		if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') out += static_cast<char>(c);
		else {
			out += '%';
			out += kHex[c >> 4];
			out += kHex[c & 15];
		}
	}
	return out;
}

namespace {

std::vector<std::string>& recent_cache() {
	static std::vector<std::string> list;
	static bool loaded = false;
	if (!loaded) {
		loaded = true;
		std::string text;
		if (files::read(attachments_root() / "recent.txt", text)) {
			size_t start = 0;
			while (start < text.size()) {
				size_t end = text.find('\n', start);
				if (end == std::string::npos) end = text.size();
				if (end > start) list.emplace_back(text.substr(start, end - start));
				start = end + 1;
			}
		}
	}
	return list;
}

} // namespace

std::vector<std::string> recent_attachments() { return recent_cache(); }

void remember_attachment(const std::string& path) {
	if (path.empty()) return;
	std::vector<std::string>& list = recent_cache();
	list.erase(std::remove(list.begin(), list.end(), path), list.end());
	list.insert(list.begin(), path);
	if (list.size() > 20) list.resize(20);
	std::string text;
	for (const std::string& p : list) text += p + "\n";
	std::error_code ec;
	fs::create_directories(attachments_root(), ec);
	files::write(attachments_root() / "recent.txt", text);
}

} // namespace ed::session
