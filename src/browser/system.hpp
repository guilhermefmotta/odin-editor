// What the embedded browser asks of the system: the user's languages (the pages get the same
// Accept-Language as the user's own browser would send) and the name of the default browser
// ("Open in Safari"). Not pure: macOS' preferences, Windows' registry and locale, Linux' LANG.
#pragma once

#include <string>
#include <vector>

namespace ed::browser {

// best first: "en-BR", "pt-BR" (BCP 47); empty when the system says nothing
std::vector<std::string> system_languages();
// "Safari", "Google Chrome", "Firefox"...; "" when unknown
std::string default_browser_name();

} // namespace ed::browser
