#include "session/doc_extract.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <map>
#include <utility>

namespace ed::session {

namespace {

std::string lower_ext(const fs::path& path) {
	std::string ext = path.extension().string();
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return ext;
}

uint32_t u16(std::string_view s, size_t at) {
	if (at + 2 > s.size()) return 0;
	return static_cast<uint32_t>(static_cast<unsigned char>(s[at])) | (static_cast<uint32_t>(static_cast<unsigned char>(s[at + 1])) << 8);
}

uint32_t u32(std::string_view s, size_t at) {
	if (at + 4 > s.size()) return 0;
	return u16(s, at) | (u16(s, at + 2) << 16);
}

struct ZipEntry {
	std::string name;
	uint32_t method = 0, compressed = 0, size = 0, local = 0;
};

std::vector<ZipEntry> zip_directory(std::string_view zip) {
	std::vector<ZipEntry> out;
	if (zip.size() < 22) return out;
	// the end of central directory record: within the last 64 KB + 22 bytes (a comment may follow it)
	size_t eocd = std::string_view::npos;
	const size_t lowest = zip.size() > 65557 ? zip.size() - 65557 : 0;
	for (size_t at = zip.size() - 22 + 1; at-- > lowest;) {
		if (u32(zip, at) == 0x06054b50) {
			eocd = at;
			break;
		}
	}
	if (eocd == std::string_view::npos) return out;
	const uint32_t count = u16(zip, eocd + 10);
	size_t at = u32(zip, eocd + 16);
	for (uint32_t i = 0; i < count && at + 46 <= zip.size(); ++i) {
		if (u32(zip, at) != 0x02014b50) break;
		ZipEntry e;
		e.method = u16(zip, at + 10);
		e.compressed = u32(zip, at + 20);
		e.size = u32(zip, at + 24);
		const uint32_t name_len = u16(zip, at + 28), extra_len = u16(zip, at + 30), comment_len = u16(zip, at + 32);
		e.local = u32(zip, at + 42);
		if (at + 46 + name_len > zip.size()) break;
		e.name = std::string(zip.substr(at + 46, name_len));
		out.push_back(std::move(e));
		at += 46 + name_len + extra_len + comment_len;
	}
	return out;
}

constexpr size_t kMaxEntry = 64u * 1024u * 1024u; // an entry larger than this is not read

std::optional<std::string> inflate_raw(std::string_view data, size_t expected) {
	std::string out;
	out.resize(std::min(std::max<size_t>(expected, 1024), kMaxEntry));
	z_stream z{};
	if (inflateInit2(&z, -MAX_WBITS) != Z_OK) return std::nullopt;
	z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
	z.avail_in = static_cast<uInt>(data.size());
	size_t written = 0;
	int rc = Z_OK;
	while (rc == Z_OK) {
		if (written == out.size()) {
			if (out.size() >= kMaxEntry) break;
			out.resize(std::min(out.size() * 2, kMaxEntry));
		}
		z.next_out = reinterpret_cast<Bytef*>(out.data() + written);
		z.avail_out = static_cast<uInt>(out.size() - written);
		rc = inflate(&z, Z_NO_FLUSH);
		written = out.size() - z.avail_out;
		if (rc == Z_BUF_ERROR && z.avail_in == 0) break;
	}
	inflateEnd(&z);
	if (rc != Z_STREAM_END && rc != Z_OK && rc != Z_BUF_ERROR) return std::nullopt;
	out.resize(written);
	return out;
}

// ---- a small XML tag walker ----

struct Tag {
	std::string_view name; // "w:p"
	std::string_view whole; // what is between < and >
	bool closing = false, self_closing = false;
};

// the next tag at or after `at`; the text before it in `text`. false: no more
bool next_tag(std::string_view xml, size_t& at, std::string_view& text, Tag& tag) {
	const size_t open = xml.find('<', at);
	if (open == std::string_view::npos) {
		text = xml.substr(at);
		at = xml.size();
		return false;
	}
	text = xml.substr(at, open - at);
	const size_t close = xml.find('>', open);
	if (close == std::string_view::npos) {
		at = xml.size();
		return false;
	}
	std::string_view inner = xml.substr(open + 1, close - open - 1);
	at = close + 1;
	tag = {};
	tag.whole = inner;
	if (!inner.empty() && inner.front() == '/') {
		tag.closing = true;
		inner.remove_prefix(1);
	}
	if (!inner.empty() && inner.back() == '/') tag.self_closing = true;
	size_t end = 0;
	while (end < inner.size() && !std::isspace(static_cast<unsigned char>(inner[end])) && inner[end] != '/') ++end;
	tag.name = inner.substr(0, end);
	return true;
}

std::string attr(std::string_view tag, std::string_view name) {
	size_t at = 0;
	while ((at = tag.find(name, at)) != std::string_view::npos) {
		const bool starts = at == 0 || std::isspace(static_cast<unsigned char>(tag[at - 1]));
		const size_t eq = at + name.size();
		if (starts && eq + 1 < tag.size() && tag[eq] == '=' && (tag[eq + 1] == '"' || tag[eq + 1] == '\'')) {
			const char q = tag[eq + 1];
			const size_t end = tag.find(q, eq + 2);
			if (end == std::string_view::npos) return {};
			return xml_unescape(tag.substr(eq + 2, end - eq - 2));
		}
		at = eq;
	}
	return {};
}

std::string cell_text(std::string s) {
	for (char& c : s)
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	std::string out;
	for (const char c : s) {
		if (c == '|') out += "\\|";
		else out += c;
	}
	while (!out.empty() && out.back() == ' ') out.pop_back();
	while (!out.empty() && out.front() == ' ') out.erase(out.begin());
	return out;
}

// rows -> a markdown table (the first row its header), at most max_rows rows below the header
std::string markdown_table(const std::vector<std::vector<std::string>>& rows, size_t max_rows, size_t max_cols, bool& truncated) {
	if (rows.empty()) return {};
	size_t cols = 0;
	for (const auto& r : rows) cols = std::max(cols, r.size());
	if (cols == 0) return {};
	if (cols > max_cols) {
		cols = max_cols;
		truncated = true;
	}
	std::string out;
	auto line = [&](const std::vector<std::string>& r) {
		out += '|';
		for (size_t c = 0; c < cols; ++c) out += " " + (c < r.size() ? cell_text(r[c]) : std::string()) + " |";
		out += '\n';
	};
	line(rows[0]);
	out += '|';
	for (size_t c = 0; c < cols; ++c) out += " --- |";
	out += '\n';
	const size_t body = rows.size() - 1;
	const size_t shown = std::min(body, max_rows);
	for (size_t i = 1; i <= shown; ++i) line(rows[i]);
	if (body > shown) {
		truncated = true;
		out += std::format("\n… {} more rows\n", body - shown);
	}
	return out;
}

void cap(Extracted& e, size_t max_bytes) {
	if (e.text.size() <= max_bytes) return;
	size_t cut = max_bytes;
	while (cut > 0 && (static_cast<unsigned char>(e.text[cut]) & 0xC0) == 0x80) --cut; // not inside a UTF-8 sequence
	const size_t nl = e.text.rfind('\n', cut);
	if (nl != std::string::npos && nl > max_bytes / 2) cut = nl;
	e.text.resize(cut);
	e.text += "\n\n… (cut: the whole file is attached)\n";
	e.truncated = true;
}

bool looks_binary(std::string_view bytes) {
	const std::string_view head = bytes.substr(0, 8192);
	return head.find('\0') != std::string_view::npos;
}

std::string with_commas(size_t n) {
	std::string s = std::to_string(n);
	for (int at = static_cast<int>(s.size()) - 3; at > 0; at -= 3) s.insert(static_cast<size_t>(at), ",");
	return s;
}

// ---- the kinds ----

std::optional<Extracted> extract_plain(std::string_view name, std::string_view bytes, const ExtractLimits& limits) {
	if (looks_binary(bytes)) return std::nullopt;
	if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
	Extracted e;
	size_t lines = 0, at = 0, kept_end = 0;
	while (at < bytes.size()) {
		size_t nl = bytes.find('\n', at);
		if (nl == std::string_view::npos) nl = bytes.size();
		++lines;
		if (lines <= limits.max_lines) kept_end = std::min(nl + 1, bytes.size());
		at = nl + 1;
	}
	e.text = std::string(bytes.substr(0, kept_end));
	if (lines > limits.max_lines) {
		if (!e.text.empty() && e.text.back() != '\n') e.text += '\n';
		e.text += std::format("… {} more lines (the whole of {} is attached)\n", with_commas(lines - limits.max_lines), name);
		e.truncated = true;
	}
	cap(e, limits.max_bytes);
	return e;
}

// records of a CSV / TSV: lines, a newline inside quotes kept in its record
std::vector<std::string_view> records(std::string_view bytes) {
	std::vector<std::string_view> out;
	size_t start = 0;
	bool quoted = false;
	for (size_t i = 0; i < bytes.size(); ++i) {
		const char c = bytes[i];
		if (c == '"') quoted = !quoted;
		else if (c == '\n' && !quoted) {
			std::string_view r = bytes.substr(start, i - start);
			if (!r.empty() && r.back() == '\r') r.remove_suffix(1);
			out.push_back(r);
			start = i + 1;
		}
	}
	if (start < bytes.size()) {
		std::string_view r = bytes.substr(start);
		if (!r.empty() && r.back() == '\r') r.remove_suffix(1);
		out.push_back(r);
	}
	while (!out.empty() && out.back().empty()) out.pop_back();
	return out;
}

std::optional<Extracted> extract_table(std::string_view name, std::string_view bytes, bool tsv, const ExtractLimits& limits) {
	if (looks_binary(bytes)) return std::nullopt;
	if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
	const std::vector<std::string_view> rows = records(bytes);
	char delimiter = '\t';
	if (!tsv) {
		// "a;b;c" (the CSV of a spreadsheet in a locale with decimal commas) or "a,b,c"
		const std::string_view first = rows.empty() ? std::string_view() : rows[0];
		const auto commas = std::count(first.begin(), first.end(), ','), semis = std::count(first.begin(), first.end(), ';');
		delimiter = semis > commas ? ';' : ',';
	}
	Extracted e;
	const std::vector<std::string> columns = rows.empty() ? std::vector<std::string>{} : split_delimited(rows[0], delimiter);
	const size_t body = rows.empty() ? 0 : rows.size() - 1;
	e.text = std::format("{}: {}, {} column{}, {} row{} below the header\n", name, tsv ? "TSV" : "CSV", columns.size(), columns.size() == 1 ? "" : "s",
		with_commas(body), body == 1 ? "" : "s");
	if (!columns.empty()) {
		e.text += "Columns: ";
		for (size_t i = 0; i < columns.size(); ++i) e.text += (i ? ", " : "") + cell_text(columns[i]);
		e.text += '\n';
	}
	const size_t shown = std::min(rows.size(), limits.max_lines + 1);
	e.text += std::format("\n```{}\n", tsv ? "tsv" : "csv");
	for (size_t i = 0; i < shown; ++i) {
		e.text += rows[i];
		e.text += '\n';
	}
	e.text += "```\n";
	if (rows.size() > shown) {
		e.text += std::format("… {} more rows (the whole file is attached)\n", with_commas(rows.size() - shown));
		e.truncated = true;
	}
	cap(e, limits.max_bytes);
	return e;
}

std::optional<Extracted> extract_docx(std::string_view zip, const ExtractLimits& limits) {
	const std::optional<std::string> doc = zip_entry(zip, "word/document.xml");
	if (!doc) return std::nullopt;
	const std::string_view xml(*doc);
	Extracted e;
	std::string para;
	int heading = 0;
	bool list_item = false, in_text = false;
	int table_depth = 0;
	std::vector<std::vector<std::string>> table;
	size_t at = 0;
	std::string_view text;
	Tag tag;
	auto end_para = [&] {
		if (table_depth > 0) {
			if (!table.empty() && !table.back().empty()) {
				std::string& cell = table.back().back();
				if (!cell.empty() && !para.empty()) cell += ' ';
				cell += para;
			}
		} else if (!para.empty()) {
			if (heading > 0) e.text += std::string(static_cast<size_t>(std::min(heading, 6)), '#') + " ";
			else if (list_item) e.text += "- ";
			e.text += para + "\n\n";
		}
		para.clear();
		heading = 0;
		list_item = false;
	};
	while (true) {
		const bool more = next_tag(xml, at, text, tag);
		if (in_text && !text.empty()) para += xml_unescape(text);
		if (!more) break;
		const std::string_view n = tag.name;
		if (n == "w:t") in_text = !tag.closing && !tag.self_closing;
		else if (n == "w:tab" && !tag.closing) para += table_depth > 0 ? ' ' : '\t';
		else if ((n == "w:br" || n == "w:cr") && !tag.closing) para += table_depth > 0 ? ' ' : '\n';
		else if (n == "w:pStyle") {
			const std::string style = attr(tag.whole, "w:val");
			if (style == "Title") heading = 1;
			else if (style.starts_with("Heading") || style.starts_with("heading")) heading = std::max(1, std::atoi(style.c_str() + 7));
		} else if (n == "w:numPr" && !tag.closing) list_item = true;
		else if (n == "w:p" && (tag.closing || tag.self_closing)) end_para();
		else if (n == "w:tbl") {
			if (!tag.closing) {
				if (++table_depth == 1) table.clear();
			} else if (--table_depth == 0) {
				e.text += markdown_table(table, limits.max_rows, limits.max_cols, e.truncated) + "\n";
				table.clear();
			}
		} else if (n == "w:tr" && !tag.closing && table_depth == 1) table.emplace_back();
		else if (n == "w:tc" && !tag.closing && table_depth == 1 && !table.empty()) table.back().emplace_back();
		if (e.text.size() > limits.max_bytes) break;
	}
	while (!e.text.empty() && e.text.back() == '\n') e.text.pop_back();
	e.text += '\n';
	cap(e, limits.max_bytes);
	return e;
}

std::vector<std::string> shared_strings(std::string_view zip) {
	std::vector<std::string> out;
	const std::optional<std::string> xml = zip_entry(zip, "xl/sharedStrings.xml");
	if (!xml) return out;
	size_t at = 0;
	std::string_view text;
	Tag tag;
	bool in_t = false, in_phonetic = false;
	std::string current;
	while (true) {
		const bool more = next_tag(*xml, at, text, tag);
		if (in_t && !in_phonetic && !text.empty()) current += xml_unescape(text);
		if (!more) break;
		if (tag.name == "t") in_t = !tag.closing && !tag.self_closing;
		else if (tag.name == "rPh") in_phonetic = !tag.closing && !tag.self_closing;
		else if (tag.name == "si") {
			if (tag.closing) out.push_back(std::move(current));
			else if (tag.self_closing) out.emplace_back();
			current.clear();
		}
	}
	return out;
}

std::optional<Extracted> extract_xlsx(std::string_view zip, const ExtractLimits& limits) {
	const std::optional<std::string> workbook = zip_entry(zip, "xl/workbook.xml");
	if (!workbook) return std::nullopt;
	const std::vector<std::string> strings = shared_strings(zip);
	// the sheets in the workbook's order: their names and parts (through the relationships)
	std::map<std::string, std::string> targets;
	if (const std::optional<std::string> rels = zip_entry(zip, "xl/_rels/workbook.xml.rels")) {
		size_t at = 0;
		std::string_view text;
		Tag tag;
		while (next_tag(*rels, at, text, tag)) {
			if (tag.name != "Relationship") continue;
			std::string target = attr(tag.whole, "Target");
			if (target.starts_with("/")) target = target.substr(1);
			else target = "xl/" + target;
			targets[attr(tag.whole, "Id")] = target;
		}
	}
	std::vector<std::pair<std::string, std::string>> sheets; // name, part
	{
		size_t at = 0;
		std::string_view text;
		Tag tag;
		int n = 0;
		while (next_tag(*workbook, at, text, tag)) {
			if (tag.name != "sheet") continue;
			++n;
			const auto it = targets.find(attr(tag.whole, "r:id"));
			sheets.emplace_back(attr(tag.whole, "name"), it != targets.end() ? it->second : std::format("xl/worksheets/sheet{}.xml", n));
		}
	}
	Extracted e;
	for (const auto& [sheet_name, part] : sheets) {
		const std::optional<std::string> xml = zip_entry(zip, part);
		if (!xml) continue;
		std::vector<std::vector<std::string>> rows;
		size_t at = 0;
		std::string_view text;
		Tag tag;
		std::string type, value;
		int column = -1;
		bool in_v = false, in_t = false;
		size_t total_rows = 0;
		while (true) {
			const bool more = next_tag(*xml, at, text, tag);
			if ((in_v || in_t) && !text.empty()) value += xml_unescape(text);
			if (!more) break;
			const std::string_view n = tag.name;
			if (n == "row" && !tag.closing) {
				++total_rows;
				if (rows.size() <= limits.max_rows) rows.emplace_back();
			} else if (n == "c" && !tag.closing) {
				type = attr(tag.whole, "t");
				column = cell_column(attr(tag.whole, "r"));
				value.clear();
				if (tag.self_closing) column = -1;
			} else if (n == "v") in_v = !tag.closing && !tag.self_closing;
			else if (n == "t") in_t = !tag.closing && !tag.self_closing;
			else if (n == "c" && tag.closing) {
				std::string shown = value;
				if (type == "s") {
					const int index = std::atoi(value.c_str());
					shown = index >= 0 && static_cast<size_t>(index) < strings.size() ? strings[static_cast<size_t>(index)] : std::string();
				} else if (type == "b") shown = value == "1" ? "TRUE" : "FALSE";
				if (!rows.empty() && total_rows <= limits.max_rows + 1) {
					auto& row = rows.back();
					const size_t col = column >= 0 ? static_cast<size_t>(column) : row.size();
					if (col < limits.max_cols + 1) {
						if (row.size() <= col) row.resize(col + 1);
						row[col] = std::move(shown);
					}
				}
				column = -1;
				value.clear();
			}
		}
		// empty trailing rows left out
		while (!rows.empty() && std::all_of(rows.back().begin(), rows.back().end(), [](const std::string& s) { return s.empty(); })) rows.pop_back();
		e.text += std::format("## Sheet: {}\n\n", sheet_name.empty() ? part : sheet_name);
		if (rows.empty()) {
			e.text += "(empty)\n\n";
			continue;
		}
		std::string table = markdown_table(rows, limits.max_rows, limits.max_cols, e.truncated);
		if (total_rows > rows.size() && table.find("more rows") == std::string::npos) {
			table += std::format("\n… {} more rows\n", total_rows - rows.size());
			e.truncated = true;
		}
		e.text += table + "\n";
		if (e.text.size() > limits.max_bytes) break;
	}
	if (e.text.empty()) return std::nullopt;
	cap(e, limits.max_bytes);
	return e;
}

std::optional<Extracted> extract_pptx(std::string_view zip, const ExtractLimits& limits) {
	std::vector<std::pair<int, std::string>> slides;
	for (const std::string& name : zip_names(zip)) {
		if (!name.starts_with("ppt/slides/slide") || !name.ends_with(".xml")) continue;
		slides.emplace_back(std::atoi(name.c_str() + 16), name);
	}
	if (slides.empty()) return std::nullopt;
	std::sort(slides.begin(), slides.end());
	Extracted e;
	for (const auto& [number, part] : slides) {
		const std::optional<std::string> xml = zip_entry(zip, part);
		if (!xml) continue;
		e.text += std::format("## Slide {}\n\n", number);
		size_t at = 0;
		std::string_view text;
		Tag tag;
		bool in_t = false;
		std::string para;
		while (true) {
			const bool more = next_tag(*xml, at, text, tag);
			if (in_t && !text.empty()) para += xml_unescape(text);
			if (!more) break;
			if (tag.name == "a:t") in_t = !tag.closing && !tag.self_closing;
			else if (tag.name == "a:br") para += '\n';
			else if (tag.name == "a:p" && (tag.closing || tag.self_closing)) {
				if (!para.empty()) e.text += para + "\n";
				para.clear();
			}
		}
		e.text += '\n';
		if (e.text.size() > limits.max_bytes) break;
	}
	cap(e, limits.max_bytes);
	return e;
}

} // namespace

DocKind doc_kind(const fs::path& path) {
	const std::string ext = lower_ext(path);
	if (ext == ".csv" || ext == ".tsv") return DocKind::Table;
	if (ext == ".docx") return DocKind::Word;
	if (ext == ".xlsx" || ext == ".xlsm") return DocKind::Sheet;
	if (ext == ".pptx") return DocKind::Slides;
	if (ext == ".pdf") return DocKind::Pdf;
	static const char* const kText[] = { ".txt", ".md", ".markdown", ".json", ".jsonl", ".ndjson", ".xml", ".log", ".yaml", ".yml", ".toml", ".ini",
		".html", ".htm", ".sql", ".rst", ".tex", ".srt", ".vtt", ".env", ".cfg", ".conf", ".properties" };
	for (const char* t : kText)
		if (ext == t) return DocKind::Text;
	return DocKind::None;
}

std::optional<Extracted> extract_text(DocKind kind, std::string_view name, std::string_view bytes, const ExtractLimits& limits) {
	switch (kind) {
	case DocKind::Text: return extract_plain(name, bytes, limits);
	case DocKind::Table: {
		const std::string n(name);
		return extract_table(name, bytes, lower_ext(fs::path(n)) == ".tsv", limits);
	}
	case DocKind::Word: return extract_docx(bytes, limits);
	case DocKind::Sheet: return extract_xlsx(bytes, limits);
	case DocKind::Slides: return extract_pptx(bytes, limits);
	default: return std::nullopt;
	}
}

std::vector<std::string> zip_names(std::string_view zip) {
	std::vector<std::string> out;
	for (ZipEntry& e : zip_directory(zip)) out.push_back(std::move(e.name));
	return out;
}

std::optional<std::string> zip_entry(std::string_view zip, std::string_view name) {
	for (const ZipEntry& e : zip_directory(zip)) {
		if (e.name != name) continue;
		if (u32(zip, e.local) != 0x04034b50) return std::nullopt;
		const size_t data = static_cast<size_t>(e.local) + 30 + u16(zip, e.local + 26) + u16(zip, e.local + 28);
		if (data > zip.size() || e.compressed > zip.size() - data || e.size > kMaxEntry) return std::nullopt;
		const std::string_view raw = zip.substr(data, e.compressed);
		if (e.method == 0) return std::string(raw);
		if (e.method == 8) return inflate_raw(raw, e.size);
		return std::nullopt;
	}
	return std::nullopt;
}

std::string xml_unescape(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] != '&') {
			out += text[i];
			continue;
		}
		const size_t semi = text.find(';', i);
		if (semi == std::string_view::npos || semi - i > 10) {
			out += '&';
			continue;
		}
		const std::string_view entity = text.substr(i + 1, semi - i - 1);
		if (entity == "amp") out += '&';
		else if (entity == "lt") out += '<';
		else if (entity == "gt") out += '>';
		else if (entity == "quot") out += '"';
		else if (entity == "apos") out += '\'';
		else if (!entity.empty() && entity[0] == '#') {
			const bool hex = entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X');
			const unsigned long cp = std::strtoul(std::string(entity.substr(hex ? 2 : 1)).c_str(), nullptr, hex ? 16 : 10);
			// UTF-8
			if (cp < 0x80) out += static_cast<char>(cp);
			else if (cp < 0x800) {
				out += static_cast<char>(0xC0 | (cp >> 6));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			} else if (cp < 0x10000) {
				out += static_cast<char>(0xE0 | (cp >> 12));
				out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			} else if (cp < 0x110000) {
				out += static_cast<char>(0xF0 | (cp >> 18));
				out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
				out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
				out += static_cast<char>(0x80 | (cp & 0x3F));
			}
		} else {
			out += text.substr(i, semi - i + 1);
		}
		i = semi;
	}
	return out;
}

int cell_column(std::string_view ref) {
	int col = 0;
	size_t i = 0;
	while (i < ref.size() && std::isalpha(static_cast<unsigned char>(ref[i]))) {
		col = col * 26 + (std::toupper(static_cast<unsigned char>(ref[i])) - 'A' + 1);
		++i;
	}
	if (i == 0) return -1;
	return col - 1;
}

std::vector<std::string> split_delimited(std::string_view line, char delimiter) {
	std::vector<std::string> out;
	std::string field;
	bool quoted = false;
	for (size_t i = 0; i < line.size(); ++i) {
		const char c = line[i];
		if (quoted) {
			if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
				field += '"';
				++i;
			} else if (c == '"') quoted = false;
			else field += c;
		} else if (c == '"' && field.empty()) quoted = true;
		else if (c == delimiter) out.push_back(std::exchange(field, {}));
		else field += c;
	}
	out.push_back(std::move(field));
	return out;
}

} // namespace ed::session
