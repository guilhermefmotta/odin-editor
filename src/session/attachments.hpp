// What the composer of an agent session sends besides its text: images
// (dropped, pasted), files attached (documents, files outside the session's
// folders) and the "@path" mentions dropped files become.
//
// Claude Code's stream-json input takes a user message whose content is an
// array of blocks: {"type":"image","source":{"type":"base64","media_type":
// "image/png","data":...}} and {"type":"text","text":...}; "@path" in the text
// (quoted when it has spaces: @"a b/c.txt") is read by Claude Code itself.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

namespace fs = std::filesystem;

struct ImageAttachment {
	std::string name;       // shown on its chip
	std::string media_type; // image/png, image/jpeg, image/gif, image/webp
	std::string data;       // the file's bytes
	int width = 0, height = 0; // 0 when not known
	// markdown sent with the next message's text (an element picked in the browser, its console
	// errors): the chip shows `name`; `data` may be empty then (no picture)
	std::string context;
};

// what the API takes per image
inline constexpr size_t kMaxImageBytes = 5u * 1024u * 1024u;
inline constexpr int kMaxImageSide = 8000;

// "image/png" for a.png ... ; "" when the extension is no image Claude reads
std::string image_media_type(const fs::path& path);
// an image file read for sending; nullopt with `error` set when it cannot be
std::optional<ImageAttachment> image_from_file(const fs::path& path, std::string& error);
// pixels (the clipboard) as a PNG, made smaller until it fits kMaxImageBytes
std::optional<ImageAttachment> image_from_rgba(const unsigned char* rgba, int width, int height, std::string name, std::string& error);

// "@src/a.go " for a path below `cwd`, "@/abs/path " outside it, quoted when it has spaces
std::string mention_for(const fs::path& path, const fs::path& cwd);

std::string base64(std::string_view bytes);

struct Extent {
	float width = 0.0f, height = 0.0f;
};
// `width` x `height` made to fit in max_w x max_h, its shape kept (never larger than it is)
Extent fit_extent(int width, int height, float max_w, float max_h);
// a thumbnail's width for a picture of `height` (0 when not known yet: a 4:3 box)
float thumbnail_width(int width, int height, float thumb_height);

// base64 text back to bytes (whitespace skipped); nullopt when it is not base64
std::optional<std::string> base64_decode(std::string_view text);

// ---------------------------------------------------------------------------
//  Files attached to a message (a csv, a pdf, a docx from Downloads...)
// ---------------------------------------------------------------------------
//
// A chip above the composer and an "@name" token in the text ("compare @vendas.csv with
// @relatorio.pdf"). A file outside the session's folders is copied into the session's attachments
// folder (<config>/attachments/<session>/<hash>/<name>), which the engine gets as an extra folder;
// an Office document gets its text next to it (<name>.md, session/doc_extract).
//
// Every engine gets the message's text followed by the list of what is attached (the trailer
// below: Claude Code reads the @paths; a transcript shows the chips again from it); an ACP agent
// gets resource_link blocks too, and the text of text-like files and documents as embedded
// resources (or in the prompt when it takes none).

inline constexpr uint64_t kMaxAttachmentBytes = 50ull * 1024ull * 1024ull;

struct FileAttachment {
	std::string name;      // the "@name" token (no spaces), unique within the message
	std::string path;      // what the bot reads (absolute, '/'): the copy when it came from outside
	std::string original;  // where the user took it from ("" when it is `path`)
	std::string mime;      // "text/csv", "application/pdf"...
	uint64_t size = 0;
	std::string text_path; // the extracted text next to the copy (Office documents), "" none
	std::string text;      // the text of a text-like file / a document (capped), "" none: embedded for ACP
};

// a file of a sent message, as the transcript keeps it (the chips under "You")
struct AttachedFile {
	std::string name, path, text_path;
	std::string kind, size; // "CSV", "1.2 KB" (as written in the trailer)
	int image = 0;          // > 0: the message's image of that number (1-based), no path
};

std::string attachment_mime(const fs::path& path);
// "CSV", "PDF", "Word document", "Excel spreadsheet", "PNG image", "text"...
std::string attachment_kind(const fs::path& path);
// what the @ list and a drop make a chip of (not a mention): pdf, Office, csv / tsv, OpenDocument, rtf
bool is_document(const fs::path& path);
std::string human_size(uint64_t bytes);
// a file's name as a token: whitespace made '-' ("my report.pdf" -> "my-report.pdf")
std::string token_name(std::string_view file_name);
// `name`, or "name-2.ext", "name-3.ext"... when it is taken already
std::string unique_token(const std::string& name, const std::vector<std::string>& taken);
// [from, to) byte ranges of "@name" tokens in `line` (whole tokens: after a space / '(' / the start,
// before a space / punctuation / the end)
std::vector<std::pair<int, int>> token_ranges(std::string_view line, const std::vector<std::string>& names);

// the list after the text ("" when nothing is attached):
//   <attachments>
//   - @vendas.csv: @/abs/vendas.csv (CSV, 1.2 KB)
//   - @rel.docx: @/abs/rel.docx (Word document, 40 KB); its text, extracted: @/abs/rel.docx.md
//   - @pasted-image-1.png: [image 1: pasted-image-1.png] (PNG image, 120 KB)
//   </attachments>
std::string attachments_trailer(const std::vector<FileAttachment>& files, const std::vector<ImageAttachment>& images);
// `text` and its trailer
std::string with_attachments(const std::string& text, const std::vector<FileAttachment>& files, const std::vector<ImageAttachment>& images);
// a message's text without its trailer, and what it listed; nullopt when it has none
struct SplitMessage {
	std::string text;
	std::vector<AttachedFile> files;
};
std::optional<SplitMessage> split_attachments(std::string_view text);

// the folder of every session's attachments (<config>/attachments) and one session's
fs::path attachments_root();
fs::path session_attachments_dir(const std::string& session_key);
// FNV-1a 64 of the bytes, as 16 hex digits (the copies' folders: one per content)
std::string content_hash(std::string_view bytes);
// `path` is in `cwd` or in one of `dirs` (what the session reaches)
bool in_reach(const fs::path& path, const fs::path& cwd, const std::vector<std::string>& dirs);
// file:///a%20b/c.csv
std::string file_uri(const std::string& path);
// the files attached before (absolute paths, most recent first, at most 20; <config>/attachments/recent.txt)
std::vector<std::string> recent_attachments();
void remember_attachment(const std::string& path);
} // namespace ed::session
