#include "core/zip_read.hpp"

#include <algorithm>
#include <cstring>

namespace ed::zip {

namespace {

uint16_t u16(std::string_view d, size_t at) {
	return static_cast<uint16_t>(static_cast<unsigned char>(d[at]) | (static_cast<unsigned char>(d[at + 1]) << 8));
}
uint32_t u32(std::string_view d, size_t at) { return static_cast<uint32_t>(u16(d, at)) | (static_cast<uint32_t>(u16(d, at + 2)) << 16); }

bool iequal(std::string_view a, std::string_view b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i) {
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') x = static_cast<char>(x - 'A' + 'a');
		if (y >= 'A' && y <= 'Z') y = static_cast<char>(y - 'A' + 'a');
		if (x != y) return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
//  inflate: canonical Huffman codes decoded bit by bit from their counts (zlib's puff.c design)
// ---------------------------------------------------------------------------

constexpr int kMaxBits = 15;

struct Huffman {
	short count[kMaxBits + 1] = {};
	short symbol[288] = {};
};

class Inflater {
public:
	Inflater(std::string_view in, size_t max) : in_(in), max_(max) {}

	bool run() {
		int last = 0;
		do {
			last = bits(1);
			const int type = bits(2);
			if (error_) return false;
			bool ok = false;
			if (type == 0) ok = stored();
			else if (type == 1) ok = fixed();
			else if (type == 2) ok = dynamic();
			if (!ok || error_) return false;
		} while (!last);
		return true;
	}
	std::string out;

private:
	int bits(int need) {
		long value = bitbuf_;
		while (bitcnt_ < need) {
			if (pos_ >= in_.size()) {
				error_ = true;
				return 0;
			}
			value |= static_cast<long>(static_cast<unsigned char>(in_[pos_++])) << bitcnt_;
			bitcnt_ += 8;
		}
		bitbuf_ = static_cast<int>(value >> need);
		bitcnt_ -= need;
		return static_cast<int>(value & ((1L << need) - 1));
	}

	bool stored() {
		bitbuf_ = 0;
		bitcnt_ = 0;
		if (pos_ + 4 > in_.size()) return false;
		const unsigned len = static_cast<unsigned char>(in_[pos_]) | (static_cast<unsigned char>(in_[pos_ + 1]) << 8);
		const unsigned nlen = static_cast<unsigned char>(in_[pos_ + 2]) | (static_cast<unsigned char>(in_[pos_ + 3]) << 8);
		pos_ += 4;
		if (len != (~nlen & 0xFFFF)) return false;
		if (pos_ + len > in_.size() || out.size() + len > max_) return false;
		out.append(in_.data() + pos_, len);
		pos_ += len;
		return true;
	}

	int decode(const Huffman& h) {
		int code = 0, first = 0, index = 0;
		for (int len = 1; len <= kMaxBits; ++len) {
			code |= bits(1);
			if (error_) return -1;
			const int count = h.count[len];
			if (code - count < first) return h.symbol[index + (code - first)];
			index += count;
			first += count;
			first <<= 1;
			code <<= 1;
		}
		return -1;
	}

	// 0: complete, > 0 incomplete (allowed for distance codes of one symbol), < 0 over-subscribed
	static int construct(Huffman& h, const short* length, int n) {
		for (int len = 0; len <= kMaxBits; ++len) h.count[len] = 0;
		for (int symbol = 0; symbol < n; ++symbol) h.count[length[symbol]]++;
		if (h.count[0] == n) return 0;
		int left = 1;
		for (int len = 1; len <= kMaxBits; ++len) {
			left <<= 1;
			left -= h.count[len];
			if (left < 0) return left;
		}
		short offs[kMaxBits + 1];
		offs[1] = 0;
		for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = static_cast<short>(offs[len] + h.count[len]);
		for (int symbol = 0; symbol < n; ++symbol)
			if (length[symbol] != 0) h.symbol[offs[length[symbol]]++] = static_cast<short>(symbol);
		return left;
	}

	bool codes(const Huffman& lencode, const Huffman& distcode) {
		static const short lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
		static const short lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
		static const short dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
			4097, 6145, 8193, 12289, 16385, 24577 };
		static const short dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
		for (;;) {
			int symbol = decode(lencode);
			if (symbol < 0) return false;
			if (symbol < 256) {
				if (out.size() >= max_) return false;
				out.push_back(static_cast<char>(symbol));
			} else if (symbol == 256) {
				return true;
			} else {
				symbol -= 257;
				if (symbol >= 29) return false;
				const int len = lbase[symbol] + bits(lext[symbol]);
				symbol = decode(distcode);
				if (symbol < 0 || symbol >= 30) return false;
				const size_t dist = static_cast<size_t>(dbase[symbol] + bits(dext[symbol]));
				if (error_ || dist > out.size() || out.size() + static_cast<size_t>(len) > max_) return false;
				const size_t from = out.size() - dist;
				for (int i = 0; i < len; ++i) out.push_back(out[from + static_cast<size_t>(i)]); // may overlap
			}
		}
	}

	bool fixed() {
		static Huffman lencode, distcode;
		static bool built = false;
		if (!built) {
			short lengths[288];
			int symbol = 0;
			for (; symbol < 144; ++symbol) lengths[symbol] = 8;
			for (; symbol < 256; ++symbol) lengths[symbol] = 9;
			for (; symbol < 280; ++symbol) lengths[symbol] = 7;
			for (; symbol < 288; ++symbol) lengths[symbol] = 8;
			construct(lencode, lengths, 288);
			for (symbol = 0; symbol < 30; ++symbol) lengths[symbol] = 5;
			construct(distcode, lengths, 30);
			built = true;
		}
		return codes(lencode, distcode);
	}

	bool dynamic() {
		static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
		short lengths[320] = {};
		const int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
		if (error_ || nlen > 286 || ndist > 30) return false;
		int index = 0;
		for (; index < ncode; ++index) lengths[order[index]] = static_cast<short>(bits(3));
		for (; index < 19; ++index) lengths[order[index]] = 0;
		Huffman lencode, distcode;
		if (construct(lencode, lengths, 19) != 0) return false;
		index = 0;
		while (index < nlen + ndist) {
			int symbol = decode(lencode);
			if (symbol < 0) return false;
			if (symbol < 16) {
				lengths[index++] = static_cast<short>(symbol);
			} else {
				short len = 0;
				if (symbol == 16) {
					if (index == 0) return false;
					len = lengths[index - 1];
					symbol = 3 + bits(2);
				} else if (symbol == 17) {
					symbol = 3 + bits(3);
				} else {
					symbol = 11 + bits(7);
				}
				if (error_ || index + symbol > nlen + ndist) return false;
				while (symbol--) lengths[index++] = len;
			}
		}
		if (lengths[256] == 0) return false;
		const int err = construct(lencode, lengths, nlen);
		if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) return false;
		const int derr = construct(distcode, lengths + nlen, ndist);
		if (derr < 0 || (derr > 0 && ndist - distcode.count[0] != 1)) return false;
		return codes(lencode, distcode);
	}

	std::string_view in_;
	size_t pos_ = 0, max_;
	int bitbuf_ = 0, bitcnt_ = 0;
	bool error_ = false;
};

} // namespace

std::optional<std::string> inflate(std::string_view deflated, size_t max_size) {
	Inflater inflater(deflated, max_size);
	if (!inflater.run()) return std::nullopt;
	return std::move(inflater.out);
}

bool Archive::open(std::string_view data) {
	data_ = data;
	entries_.clear();
	if (data.size() < 22) return false;
	// the end of central directory record: within the last 64 KiB + 22 bytes (a comment may follow it)
	const size_t lowest = data.size() > 65557 ? data.size() - 65557 : 0;
	size_t eocd = std::string_view::npos;
	for (size_t at = data.size() - 22 + 1; at-- > lowest;) {
		if (u32(data, at) == 0x06054b50) {
			eocd = at;
			break;
		}
	}
	if (eocd == std::string_view::npos) return false;
	const uint16_t count = u16(data, eocd + 10);
	const uint32_t dir_size = u32(data, eocd + 12), dir_offset = u32(data, eocd + 16);
	if (static_cast<uint64_t>(dir_offset) + dir_size > data.size()) return false;
	size_t at = dir_offset;
	for (uint16_t i = 0; i < count; ++i) {
		if (at + 46 > data.size() || u32(data, at) != 0x02014b50) return false;
		Entry e;
		e.method = u16(data, at + 10);
		e.compressed = u32(data, at + 20);
		e.size = u32(data, at + 24);
		const uint16_t name_len = u16(data, at + 28), extra_len = u16(data, at + 30), comment_len = u16(data, at + 32);
		e.local_offset = u32(data, at + 42);
		if (at + 46 + name_len > data.size()) return false;
		e.name.assign(data.data() + at + 46, name_len);
		std::replace(e.name.begin(), e.name.end(), '\\', '/');
		entries_.push_back(std::move(e));
		at += 46 + static_cast<size_t>(name_len) + extra_len + comment_len;
	}
	return true;
}

const Entry* Archive::find(std::string_view name) const {
	for (const Entry& e : entries_)
		if (e.name == name) return &e;
	return nullptr;
}

const Entry* Archive::find_nocase(std::string_view name) const {
	for (const Entry& e : entries_)
		if (iequal(e.name, name)) return &e;
	return nullptr;
}

std::optional<std::string> Archive::read(const Entry& e, size_t max_size) const {
	if (e.size > max_size) return std::nullopt;
	const size_t at = e.local_offset;
	if (at + 30 > data_.size() || u32(data_, at) != 0x04034b50) return std::nullopt;
	const size_t start = at + 30 + u16(data_, at + 26) + u16(data_, at + 28);
	if (start > data_.size() || e.compressed > data_.size() - start) return std::nullopt;
	const std::string_view raw = data_.substr(start, e.compressed);
	if (e.method == 0) return std::string(raw);
	if (e.method != 8) return std::nullopt;
	auto out = inflate(raw, max_size);
	if (!out || out->size() != e.size) return std::nullopt;
	return out;
}

std::optional<std::string> Archive::read(std::string_view name, size_t max_size) const {
	const Entry* e = find(name);
	return e ? read(*e, max_size) : std::nullopt;
}

} // namespace ed::zip
