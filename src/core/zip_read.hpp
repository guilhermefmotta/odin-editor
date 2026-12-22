// Reading a zip archive in memory (a VS Code extension's .vsix): its central directory, and an
// entry's bytes, stored or deflated (RFC 1951, decoded here: no zlib needed, so the unit tests and
// every platform build it as is). Pure and exception-free; hostile input gives errors, never a crash
// (every offset checked, sizes capped).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::zip {

struct Entry {
	std::string name;          // '/' separators, as stored
	uint16_t method = 0;       // 0 stored, 8 deflated
	uint32_t compressed = 0, size = 0;
	uint32_t local_offset = 0; // its local header
};

class Archive {
public:
	// false when `data` is not a zip (no end of central directory, a broken directory)
	bool open(std::string_view data);
	const std::vector<Entry>& entries() const { return entries_; }
	const Entry* find(std::string_view name) const;          // exact name
	const Entry* find_nocase(std::string_view name) const;   // ASCII case-insensitive
	// the entry's bytes; nullopt when it cannot be read (unsupported method, corrupt, over `max_size`)
	std::optional<std::string> read(const Entry& entry, size_t max_size = 64u << 20) const;
	std::optional<std::string> read(std::string_view name, size_t max_size = 64u << 20) const;

private:
	std::string_view data_;
	std::vector<Entry> entries_;
};

// raw deflate -> bytes (at most max_size); nullopt on a corrupt stream
std::optional<std::string> inflate(std::string_view deflated, size_t max_size = 64u << 20);

} // namespace ed::zip
