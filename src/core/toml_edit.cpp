#include "core/toml_edit.hpp"

#include <cctype>
#include <cmath>
#include <format>

namespace ed::toml_edit {

namespace {

struct Line {
	size_t begin = 0, end = 0; // [begin, end) without the '\n'
};

std::vector<Line> lines_of(const std::string& text) {
	std::vector<Line> out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		out.push_back({ start, end });
		if (end == text.size()) break;
		start = end + 1;
	}
	return out;
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

// "[editor]" -> "editor", "[[panels]]" -> "[panels]" (marked as an array), else nullopt-like ""
bool header_of(std::string_view line, std::string& name, bool& array) {
	line = trim(line);
	if (line.size() < 2 || line.front() != '[') return false;
	array = line.size() > 3 && line[1] == '[';
	const size_t close = line.find(']');
	if (close == std::string_view::npos) return false;
	name = std::string(trim(line.substr(array ? 2 : 1, close - (array ? 2 : 1))));
	return true;
}

// the key of "key = value" (outside strings it is plain), empty when the line is not one
std::string key_of(std::string_view line) {
	line = trim(line);
	if (line.empty() || line.front() == '#' || line.front() == '[') return {};
	const size_t eq = line.find('=');
	if (eq == std::string_view::npos) return {};
	std::string key(trim(line.substr(0, eq)));
	if (key.size() >= 2 && (key.front() == '"' || key.front() == '\'')) key = key.substr(1, key.size() - 2);
	return key;
}

// where a value's trailing comment starts (outside quotes), npos if none
size_t comment_at(std::string_view value) {
	bool in_string = false;
	char quote_char = 0;
	for (size_t i = 0; i < value.size(); ++i) {
		const char c = value[i];
		if (in_string) {
			if (c == '\\' && quote_char == '"') ++i;
			else if (c == quote_char) in_string = false;
		} else if (c == '"' || c == '\'') {
			in_string = true;
			quote_char = c;
		} else if (c == '#') {
			return i;
		}
	}
	return std::string_view::npos;
}

} // namespace

std::string quote(std::string_view text) {
	std::string out = "\"";
	for (char c : text) {
		if (c == '"' || c == '\\') out += '\\';
		if (c == '\n') {
			out += "\\n";
			continue;
		}
		out += c;
	}
	return out + "\"";
}

std::string boolean(bool value) { return value ? "true" : "false"; }

std::string number(double value) {
	if (std::fabs(value - std::round(value)) < 1e-9) return std::format("{}", static_cast<long long>(std::llround(value)));
	return std::format("{}", value);
}

std::string string_array(const std::vector<std::string>& items) {
	std::string out = "[";
	for (size_t i = 0; i < items.size(); ++i) {
		if (i) out += ", ";
		out += quote(items[i]);
	}
	return out + "]";
}

std::string set(std::string text, std::string_view section, std::string_view key, std::string_view literal) {
	const std::vector<Line> lines = lines_of(text);
	std::string current; // "" before the first table
	bool in_array = false, found_section = section.empty();
	size_t last_in_section = std::string::npos; // end of the last key line of the section
	size_t section_header_end = std::string::npos;
	size_t first_header = std::string::npos;
	for (const Line& l : lines) {
		const std::string_view line = std::string_view(text).substr(l.begin, l.end - l.begin);
		std::string name;
		bool array = false;
		if (header_of(line, name, array)) {
			if (first_header == std::string::npos) first_header = l.begin;
			current = name;
			in_array = array;
			if (!array && name == section) {
				found_section = true;
				section_header_end = l.end;
			}
			continue;
		}
		if (in_array || current != section) continue;
		const std::string k = key_of(line);
		if (k.empty()) continue;
		last_in_section = l.end;
		if (k != key) continue;
		// replace the value, keep the indentation, the key spelling and a trailing comment
		const size_t eq = line.find('=');
		std::string_view value = line.substr(eq + 1);
		const size_t hash = comment_at(value);
		std::string tail;
		if (hash != std::string_view::npos) tail = "  " + std::string(value.substr(hash));
		const std::string replaced = std::string(line.substr(0, eq)) + "= " + std::string(literal) + tail;
		text.replace(l.begin, l.end - l.begin, replaced);
		return text;
	}
	const std::string entry = std::string(key) + " = " + std::string(literal);
	if (section.empty()) {
		// before the first table, after the last top-level key
		if (last_in_section != std::string::npos) text.insert(last_in_section, "\n" + entry);
		else if (first_header != std::string::npos) text.insert(first_header, entry + "\n\n");
		else text += (text.empty() || text.back() == '\n' ? "" : "\n") + entry + "\n";
		return text;
	}
	if (found_section) {
		const size_t at = last_in_section != std::string::npos ? last_in_section : section_header_end;
		text.insert(at, "\n" + entry);
		return text;
	}
	if (!text.empty() && text.back() != '\n') text += '\n';
	text += "\n[" + std::string(section) + "]\n" + entry + "\n";
	return text;
}

std::string set_table_array(std::string text, std::string_view name, const std::vector<std::string>& blocks) {
	const std::vector<Line> lines = lines_of(text);
	std::string out;
	size_t insert_at = std::string::npos;
	bool skipping = false;
	for (const Line& l : lines) {
		const std::string_view line = std::string_view(text).substr(l.begin, l.end - l.begin);
		std::string header;
		bool array = false;
		if (header_of(line, header, array)) skipping = array && header == name;
		if (skipping) {
			if (insert_at == std::string::npos) insert_at = out.size();
			continue;
		}
		out.append(line);
		out += '\n';
	}
	if (!text.empty() && text.back() != '\n' && !out.empty()) out.pop_back(); // the last line had no '\n'
	std::string written;
	for (const std::string& block : blocks) {
		written += "[[" + std::string(name) + "]]\n" + block;
		if (!block.empty() && block.back() != '\n') written += '\n';
		written += '\n';
	}
	if (insert_at == std::string::npos) {
		if (!blocks.empty()) {
			if (!out.empty() && out.back() != '\n') out += '\n';
			if (!out.empty()) out += '\n';
			out += written;
		}
	} else {
		out.insert(insert_at, written);
	}
	// no run of more than two blank lines where blocks were removed
	for (size_t at; (at = out.find("\n\n\n\n")) != std::string::npos;) out.erase(at, 1);
	return out;
}

std::set<std::string> keys(std::string_view text) {
	std::set<std::string> out;
	std::string current;
	bool in_array = false;
	const std::string owned(text);
	for (const Line& l : lines_of(owned)) {
		const std::string_view line = std::string_view(owned).substr(l.begin, l.end - l.begin);
		std::string name;
		bool array = false;
		if (header_of(line, name, array)) {
			current = name;
			in_array = array;
			continue;
		}
		if (in_array) continue;
		const std::string k = key_of(line);
		if (!k.empty()) out.insert(current.empty() ? k : current + "." + k);
	}
	return out;
}

} // namespace ed::toml_edit
