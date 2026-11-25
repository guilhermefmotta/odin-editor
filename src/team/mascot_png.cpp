// A mascot SVG rasterized to PNG bytes, for desktop notifications (they take an image
// file). nanosvg is compiled here once more, under its own names: Raven renames its copy.
#include "team/mascot_png.hpp"

#include "core/png_encode.hpp"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#define nsvgParse ed_nsvg_parse
#define nsvgParseFromFile ed_nsvg_parse_from_file
#define nsvgDuplicatePath ed_nsvg_duplicate_path
#define nsvgDelete ed_nsvg_delete
#define nsvgCreateRasterizer ed_nsvg_create_rasterizer
#define nsvgRasterize ed_nsvg_rasterize
#define nsvgDeleteRasterizer ed_nsvg_delete_rasterizer
#define nsvg__parseXML ed_nsvg_parse_xml
#define nsvg__colors ed_nsvg_colors
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "../../third_party/raven/third_party/nanosvg/nanosvg.h"
#include "../../third_party/raven/third_party/nanosvg/nanosvgrast.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace ed::team {

std::string mascot_png(std::string_view svg, int size) {
	std::string text(svg); // nanosvg parses in place
	NSVGimage* image = nsvgParse(text.data(), "px", 96.0f);
	if (!image) return {};
	std::string out;
	if (image->width > 0 && size > 0) {
		NSVGrasterizer* rast = nsvgCreateRasterizer();
		if (rast) {
			std::vector<unsigned char> pixels(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 0);
			nsvgRasterize(rast, image, 0, 0, static_cast<float>(size) / image->width, pixels.data(), size, size, size * 4);
			nsvgDeleteRasterizer(rast);
			out = encode_png(pixels.data(), size, size);
		}
	}
	nsvgDelete(image);
	return out;
}

} // namespace ed::team
