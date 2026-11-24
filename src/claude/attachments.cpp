#include "claude/attachments.hpp"

#include "core/files.hpp"
#include "core/png_encode.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <vector>

namespace ed::claude {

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
		error = std::format("{}: not an image Claude reads (png, jpg, gif, webp)", image.name);
		return std::nullopt;
	}
	std::error_code ec;
	const auto size = fs::file_size(path, ec);
	if (ec) {
		error = std::format("{}: cannot be read", image.name);
		return std::nullopt;
	}
	if (size > kMaxImageBytes) {
		error = std::format("{} is {:.1f} MB: Claude takes images up to 5 MB", image.name, static_cast<double>(size) / (1024.0 * 1024.0));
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
	error = "the image could not be made small enough for Claude (5 MB)";
	return std::nullopt;
}

std::string mention_for(const fs::path& path, const fs::path& cwd) {
	std::string rel = cwd.empty() ? files::generic(path) : files::relative_to(path, cwd);
	if (rel.empty() || rel.starts_with("..")) rel = files::generic(path);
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

} // namespace ed::claude
