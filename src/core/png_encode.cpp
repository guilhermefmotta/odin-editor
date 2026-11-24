// The only file that includes stb_image_write (built with its warnings off, see CMakeLists.txt).
#include "core/png_encode.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include "../../third_party/stb/stb_image_write.h"

#include <cstdlib>

namespace ed {

std::string encode_png(const unsigned char* rgba, int width, int height) {
	if (!rgba || width <= 0 || height <= 0) return {};
	int size = 0;
	unsigned char* png = stbi_write_png_to_mem(rgba, width * 4, width, height, 4, &size);
	if (!png) return {};
	std::string out(reinterpret_cast<const char*>(png), static_cast<size_t>(size));
	STBIW_FREE(png);
	return out;
}

} // namespace ed
