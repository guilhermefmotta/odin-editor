#pragma once

#include <string>
#include <string_view>

namespace ed::team {

// the SVG drawn at size x size pixels, as PNG bytes ("" when it cannot be)
std::string mascot_png(std::string_view svg, int size);

} // namespace ed::team
