// ripgrep (`rg`) behind Search in Files and the bots' `search` tool: the bundled binary found, the
// command line made from the search's options, its `--json` output read, and a search run with it.
//
// rg is shipped next to the editor (scripts/fetch_ripgrep.sh: the pinned release of scripts/ripgrep.json);
// ODIN_RG names another one ("none" turns it off); else `rg` on PATH; else none, and the built-in engine
// (features/text_search) searches as before. The built-in engine also stays for Ctrl+F, the modified open
// documents (their text, not the disk's) and a query rg refuses (Rust's regex dialect is not ECMAScript's:
// a pattern only std::regex takes falls back to it, so a bad regex is reported exactly as before).
//
// What rg searches is the workspace index's own set of files: rg walks each root (the folders the index
// never walks skipped with globs, the search scope's excluded folders too), and its results are kept only
// for files of the index (narrowed by the include / exclude fields). On top of that rg leaves out what
// .gitignore ignores ([search] respect_gitignore, on by default). Pure (no Raven); tested in
// tests/unit_ripgrep.cpp.
#pragma once

#include "features/text_search.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ed::ripgrep {

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
//  Where rg is
// ---------------------------------------------------------------------------

// The rg to run, "" when there is none. Looked up once: ODIN_RG (a path; "none" / "off" / "0": none), the
// bundled one beside the executable (Windows rg.exe; in a macOS .app Contents/MacOS/rg), then PATH.
const std::string& locate();
// locate() without the cache: `env` the value of ODIN_RG (null: unset), `exe_dir` the executable's folder
std::string locate_in(const fs::path& exe_dir, const char* env, bool search_path);

// ---------------------------------------------------------------------------
//  The command line
// ---------------------------------------------------------------------------

struct Request {
	std::string pattern;
	SearchOptions options;   // regex (else fixed strings), match_case (-s, else -i), whole_word (-w)
	int context = 0;         // -C
	size_t max_count = 0;    // matching lines per file (--max-count), 0: no limit
	std::uintmax_t max_filesize = 0; // bytes (--max-filesize), 0: no limit
	bool respect_gitignore = true;   // false: --no-ignore
	std::vector<std::string> include_types; // basename globs of an include list ("*.c"), as a file type (they do not override .gitignore)
	std::vector<std::string> globs;  // -g, in order (excludes: "!name/")
};
// argv after the program: always JSON, hidden files searched (the index has them), symlinks followed (so
// does the index), raw bytes (no BOM sniffing: columns are the file's bytes), '/' separators, no user
// config, the path "." (run in the root: globs are relative to it)
std::vector<std::string> arguments(const Request& request);

// The -g globs of a search in a root: the folders the index never walks (file_index::skipped_dirs, "!name/"),
// the plain names of the exclude list ("!name": a file or folder of that name, as GlobList excludes it),
// and `excluded_dirs` (index paths of the search scope's excluded folders) under `prefix` (the index path of
// the folder rg runs in, "" or "api/" ...) anchored to it ("!/src/gen/"). Anything that is not exactly
// expressible is left to the filter of the results (the index's set of files).
std::vector<std::string> globs(std::string_view exclude, const std::vector<std::string>& excluded_dirs, std::string_view prefix);
// The include list as rg file types: its patterns when all of them are basename wildcards ("*.c, *.h"),
// else none (a folder or path pattern: the results are filtered instead)
std::vector<std::string> include_types(std::string_view include);

// ---------------------------------------------------------------------------
//  Its JSON output
// ---------------------------------------------------------------------------

struct Submatch {
	int start = 0, end = 0; // bytes in `lines`
};
struct Event {
	enum class Type { Begin, Match, Context, End, Summary, Other };
	Type type = Type::Other;
	std::string path;  // as rg prints it ("./src/a.c" becomes "src/a.c"); non-UTF-8 names decoded from base64
	std::string lines; // the line, its terminator kept; decoded from base64 when not UTF-8
	int line_number = 0; // 1-based, 0 when absent
	std::vector<Submatch> submatches;
};
// one line of `rg --json`; nullopt when it is not JSON
std::optional<Event> parse_event(std::string_view line);
std::string decode_base64(std::string_view text);

// Splits a stream into lines (the last one without '\n' kept until more comes or finish())
class LineBuffer {
public:
	void feed(std::string_view chunk, const std::function<void(std::string_view line)>& on_line);
	void finish(const std::function<void(std::string_view line)>& on_line);

private:
	std::string pending_;
};

// Search in Files' hits of one file from its events (0-based line, byte column, the built-in preview), at most
// `max_hits`; text_search::Hit as the built-in engine makes them
void add_hits(const Event& match, std::vector<text_search::Hit>& hits, size_t max_hits);

// ---------------------------------------------------------------------------
//  Running it
// ---------------------------------------------------------------------------

enum class Outcome {
	Done,       // finished (with or without matches; errors on single paths, such as a permission, ignored)
	Stopped,    // on_event asked to stop (a limit)
	Cancelled,  // `cancelled` was set
	RegexError, // rg refused the pattern (Rust's dialect): the caller falls back to the built-in engine
	Failed,     // rg did not start or failed as a whole (message): the caller falls back too
};
struct Result {
	Outcome outcome = Outcome::Failed;
	std::string message;
	int exit_code = -1;
};
// Runs `rg args` in `cwd` (a process tree: killed with whatever it started); each JSON event goes to
// on_event, one at a time on the reader thread; returning false stops it. Blocks: call it on a worker.
Result run(const std::string& rg, const std::vector<std::string>& args, const fs::path& cwd, const std::atomic<bool>* cancelled,
	const std::function<bool(const Event&)>& on_event);
// how a finished rg is read: exit 0 / 1 done; 2 with a regex error RegexError; 2 with only per-path errors
// ("(os error N)") Done; else Failed
Outcome classify(int exit_code, std::string_view stderr_text, bool any_event);

// ---------------------------------------------------------------------------
//  Where it runs, and the built-in side
// ---------------------------------------------------------------------------

// A folder rg runs in: the index path of a file in it is `prefix` + its path below `dir`
struct SearchRoot {
	fs::path dir;
	std::string prefix; // "" (one root), "api/" (a root of several), "/abs/worktree/" (outside the roots)
};
// The roots to run in for `paths` (index paths of the files searched): each path goes to the candidate with
// the longest prefix it starts with; a candidate is narrowed to the deepest folder holding all of its paths
// (a place scope, "only these folders"); candidates with no path are dropped. Paths of no candidate go to
// `leftover` (the caller searches them itself).
std::vector<SearchRoot> plan_roots(const std::vector<SearchRoot>& candidates, const std::vector<std::string>& paths,
	std::vector<std::string>* leftover = nullptr);

// The index path of rg's `path` in `root`
std::string index_path(const SearchRoot& root, std::string_view path);

// The dirty-buffer merge: the built-in hits of the modified open documents (`overrides`: index path -> text)
// among `wanted` (all of them when null), in path order; rg's own hits of those files must be dropped
// (merge_overrides does both).
std::vector<text_search::FileHits> override_hits(const std::unordered_map<std::string, std::string>& overrides, const Matcher& matcher,
	const std::unordered_set<std::string>* wanted, size_t max_hits_per_file = text_search::kMaxHitsPerFile);
std::vector<text_search::FileHits> merge_overrides(std::vector<text_search::FileHits> from_rg,
	const std::unordered_map<std::string, std::string>& overrides, const Matcher& matcher, const std::unordered_set<std::string>* wanted,
	size_t max_hits_per_file = text_search::kMaxHitsPerFile);

} // namespace ed::ripgrep
