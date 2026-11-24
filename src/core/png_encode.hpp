// RGBA8 pixels to a PNG file in memory (stb_image_write, compiled in png_encode.cpp only).
#pragma once

#include <string>

namespace ed {

// `rgba`: width x height pixels, 4 bytes each, rows top to bottom. Empty on failure.
std::string encode_png(const unsigned char* rgba, int width, int height);

} // namespace ed
