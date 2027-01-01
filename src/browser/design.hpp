// A browser tab's design, for "@" in a session's composer (session/mention_picker: the open tabs
// are offered there): a mockup open in the embedded browser (a Claude artifact, a Stitch screen,
// any page) becomes what the agent needs to rebuild it in the feature being built.
//
// The page helper (design_expression) runs in the page and in each of its frames (a Claude
// artifact and a Stitch screen live in an iframe: a cross-site one is a target of its own,
// browser/browser.cpp runs the helper there too). Each document reports:
//   - its design tokens, counted over the visible elements: text / background / border colors,
//     font families, sizes, weights, line heights, radii, shadows, gaps and paddings
//   - its CSS custom properties (:root's --vars), the web fonts it loaded
//   - an outline of the visible structure (tag, layout, size, the key styles, the text)
//   - its HTML without scripts, with the rules of its readable stylesheets (Tailwind's generated
//     ones included), capped
// design_markdown turns the reports into the context block the message carries (with the
// screenshot), design_html into the file the agent can read in full.
//
// No Raven, no DevTools socket: tests/unit_browser checks both sides (the helper in a real Chrome).
#pragma once

#include "core/json.hpp"

#include <string>
#include <vector>

namespace ed::browser {

// the expression Runtime.evaluate runs (returnByValue): {"docs": [report, ...]} (this document and
// its same-origin frames), each report {url, title, viewport, page, elements, tokens, vars,
// fonts, outline, html}
std::string design_expression();

// the reports of every document of the page (the helper's "docs" of each frame's run, in order)
std::vector<Json> design_docs(const std::vector<Json>& results);

// the context block: what to do with it, the tokens, the structure of each document; `token`: how
// the message refers to the page ("stitch-home"); `html_path`: the full HTML's file ("" none)
std::string design_markdown(const std::vector<Json>& docs, const std::string& token, const std::string& html_path);

// the documents' HTML, one after the other (a comment names each), capped
std::string design_html(const std::vector<Json>& docs);

// a page's title / URL as a mention token ("Stitch - Home" -> "stitch-home"; "page" when nothing is left)
std::string page_token(const std::string& title, const std::string& url);

} // namespace ed::browser
