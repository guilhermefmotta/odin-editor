#include "lsp/lsp_util.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <cctype>

namespace ed::lsp {

namespace {

bool unreserved(unsigned char c) {
	return std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || c == ':';
}

int hex_value(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

// length in bytes of the UTF-8 sequence starting with `lead`
int sequence_length(unsigned char lead) {
	if (lead < 0x80) return 1;
	if ((lead >> 5) == 0x6) return 2;
	if ((lead >> 4) == 0xE) return 3;
	if ((lead >> 3) == 0x1E) return 4;
	return 1;
}

} // namespace

std::string path_to_uri(const fs::path& path) {
	std::string generic = files::generic(path);
	std::string uri = "file://";
#ifdef _WIN32
	uri += '/'; // file:///C:/...
#endif
	for (const char ch : generic) {
		const auto c = static_cast<unsigned char>(ch);
		if (unreserved(c)) uri += static_cast<char>(c);
		else {
			static const char* digits = "0123456789ABCDEF";
			uri += '%';
			uri += digits[c >> 4];
			uri += digits[c & 15];
		}
	}
	return uri;
}

fs::path uri_to_path(std::string_view uri) {
	if (uri.substr(0, 7) == "file://") uri.remove_prefix(7);
	std::string decoded;
	decoded.reserve(uri.size());
	for (size_t i = 0; i < uri.size(); ++i) {
		if (uri[i] == '%' && i + 2 < uri.size() && hex_value(uri[i + 1]) >= 0 && hex_value(uri[i + 2]) >= 0) {
			decoded += static_cast<char>(hex_value(uri[i + 1]) * 16 + hex_value(uri[i + 2]));
			i += 2;
		} else {
			decoded += uri[i];
		}
	}
#ifdef _WIN32
	if (decoded.size() > 2 && decoded[0] == '/' && decoded[2] == ':') decoded.erase(0, 1);
#endif
	return fs::path(decoded);
}

int utf16_to_byte(std::string_view line, int utf16_column) {
	int units = 0;
	size_t i = 0;
	while (i < line.size() && units < utf16_column) {
		const int length = sequence_length(static_cast<unsigned char>(line[i]));
		units += length == 4 ? 2 : 1;
		i += static_cast<size_t>(length);
	}
	return static_cast<int>(std::min(i, line.size()));
}

int byte_to_utf16(std::string_view line, int byte_column) {
	int units = 0;
	size_t i = 0;
	const size_t end = std::min(line.size(), static_cast<size_t>(std::max(0, byte_column)));
	while (i < end) {
		const int length = sequence_length(static_cast<unsigned char>(line[i]));
		units += length == 4 ? 2 : 1;
		i += static_cast<size_t>(length);
	}
	return units;
}

TextLines::TextLines(std::string text) : text_(std::move(text)) {
	starts_.push_back(0);
	for (size_t i = 0; i < text_.size(); ++i) {
		if (text_[i] == '\n') starts_.push_back(i + 1);
	}
}

std::string_view TextLines::line(int index) const {
	if (index < 0 || index >= line_count()) return {};
	const size_t start = starts_[static_cast<size_t>(index)];
	size_t end = static_cast<size_t>(index) + 1 < starts_.size() ? starts_[static_cast<size_t>(index) + 1] - 1 : text_.size();
	if (end > start && text_[end - 1] == '\r') --end;
	return std::string_view(text_).substr(start, end - start);
}

size_t TextLines::offset(LineColumn pos) const {
	if (pos.line < 0) return 0;
	if (pos.line >= line_count()) return text_.size();
	const std::string_view l = line(pos.line);
	return starts_[static_cast<size_t>(pos.line)] + std::min(l.size(), static_cast<size_t>(std::max(0, pos.column)));
}

LineColumn position_from_json(const Json& position, const LineSource& lines, bool utf8) {
	LineColumn pos;
	pos.line = position["line"].as_int();
	const int character = position["character"].as_int();
	pos.column = utf8 ? character : utf16_to_byte(lines.line(pos.line), character);
	if (utf8) pos.column = std::min(pos.column, static_cast<int>(lines.line(pos.line).size()));
	return pos;
}

Json position_to_json(int line, int byte_column, std::string_view line_text, bool utf8) {
	return Json::object({ { "line", line }, { "character", utf8 ? byte_column : byte_to_utf16(line_text, byte_column) } });
}

std::vector<TextEdit> edits_from_json(const Json& edits, const LineSource& lines, bool utf8) {
	std::vector<TextEdit> out;
	for (const Json& e : edits.items()) {
		TextEdit edit;
		edit.from = position_from_json(e["range"]["start"], lines, utf8);
		edit.to = position_from_json(e["range"]["end"], lines, utf8);
		edit.text = e["newText"].as_string();
		out.push_back(std::move(edit));
	}
	return out;
}

std::string apply_edits(const TextLines& lines, std::vector<TextEdit> edits) {
	// from the end, so earlier offsets stay valid
	std::stable_sort(edits.begin(), edits.end(), [](const TextEdit& a, const TextEdit& b) {
		return a.from.line != b.from.line ? a.from.line > b.from.line : a.from.column > b.from.column;
	});
	std::string text = lines.text();
	for (const TextEdit& e : edits) {
		const size_t from = lines.offset(e.from), to = std::max(from, lines.offset(e.to));
		text.replace(from, to - from, e.text);
	}
	return text;
}

std::string strip_snippet(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '\\' && i + 1 < text.size()) {
			out += text[++i];
			continue;
		}
		if (c != '$' || i + 1 >= text.size()) {
			out += c;
			continue;
		}
		if (std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
			while (i + 1 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 1]))) ++i;
			continue;
		}
		if (text[i + 1] == '{') {
			// ${1:default} -> default ; ${1|a,b|} -> a
			size_t j = i + 2;
			while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j]))) ++j;
			int depth = 1;
			size_t k = j;
			while (k < text.size() && depth > 0) {
				if (text[k] == '{') ++depth;
				else if (text[k] == '}') --depth;
				if (depth > 0) ++k;
			}
			std::string_view inner = j < k ? text.substr(j, k - j) : std::string_view();
			if (!inner.empty() && inner.front() == ':') out += strip_snippet(inner.substr(1));
			else if (!inner.empty() && inner.front() == '|') {
				const size_t comma = inner.find_first_of(",|", 1);
				out += inner.substr(1, comma == std::string_view::npos ? std::string_view::npos : comma - 1);
			}
			i = k;
			continue;
		}
		out += c;
	}
	return out;
}

std::string hover_text(const Json& contents) {
	if (contents.is_string()) return contents.as_string();
	if (contents.is_object()) {
		if (contents.has("kind")) return contents["value"].as_string(); // MarkupContent
		const std::string& language = contents["language"].as_string(); // MarkedString
		return language.empty() ? contents["value"].as_string() : "```" + language + "\n" + contents["value"].as_string() + "\n```";
	}
	std::string out;
	for (const Json& part : contents.items()) {
		if (!out.empty()) out += "\n\n";
		out += hover_text(part);
	}
	return out;
}

} // namespace ed::lsp
