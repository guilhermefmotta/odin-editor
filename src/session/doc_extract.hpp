// The text of a document attached to a message (session/attachments): what a bot gets besides
// the file itself when it cannot read that kind on its own, or as embedded context (ACP).
//
//   csv / tsv               its columns, row count and first rows (a markdown summary)
//   txt md json xml log ... its first lines, "… N more lines"
//   docx                    paragraphs (headings as #), tables as markdown tables
//   xlsx                    every sheet as a markdown table (shared strings resolved), capped
//   pptx                    every slide's text, "## Slide N"
//   pdf                     nothing: the engines read PDFs themselves
//
// Office files are zip archives of XML: read here with the zlib the build already has (libgit2's).
// Pure: no UI, no app; tested in tests/unit_attachments.cpp.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

namespace fs = std::filesystem;

struct ExtractLimits {
	size_t max_lines = 200;        // text / csv: the head kept
	size_t max_rows = 200;         // a sheet's / a table's rows kept
	size_t max_cols = 30;          // a sheet's columns kept
	size_t max_bytes = 200 * 1024; // the whole extraction, at most
};

enum class DocKind { None, Text, Table, Word, Sheet, Slides, Pdf };
// by extension (lower case)
DocKind doc_kind(const fs::path& path);
// Office documents: their text goes next to the copy as a sidecar .md (the engine's Read cannot parse them)
inline bool needs_sidecar(DocKind kind) { return kind == DocKind::Word || kind == DocKind::Sheet || kind == DocKind::Slides; }

struct Extracted {
	std::string text;      // markdown / plain text, capped
	bool truncated = false; // the limits cut something
};
// `bytes`: the file's content; `name`: shown in headings. nullopt: nothing to extract (a PDF, an image,
// a binary, a broken archive)
std::optional<Extracted> extract_text(DocKind kind, std::string_view name, std::string_view bytes, const ExtractLimits& limits = {});

// ---- the pieces (tested on their own) ----

// the names of a zip archive's entries; empty when it is no zip
std::vector<std::string> zip_names(std::string_view zip);
// one entry's bytes (stored or deflated); nullopt when it is not there or cannot be read
std::optional<std::string> zip_entry(std::string_view zip, std::string_view name);
// &amp; &lt; &gt; &quot; &apos; &#N; &#xN; decoded
std::string xml_unescape(std::string_view text);
// "B12" -> 1 (columns from 0); -1 when it is not a cell reference
int cell_column(std::string_view ref);
// one CSV / TSV line split into fields ("a,""b"",c" quotes handled)
std::vector<std::string> split_delimited(std::string_view line, char delimiter);

} // namespace ed::session
