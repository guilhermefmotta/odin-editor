// The picker's DevTools side (no Raven): an element the picker chose (Overlay.inspectNodeRequested's
// backendNodeId) or a selector matched -> the page helper's report on it, a selector checked to
// be unique in the page, and a picture of it (Page.captureScreenshot clipped to its box).
// Also the page queries the agent tools run (browser_dom_query).
#pragma once

#include "browser/cdp.hpp"
#include "browser/picker.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace ed::browser {

using InspectDone = std::function<void(std::optional<PickedElement> element, std::string error)>;

// `node`: {"backendNodeId": N} or {"objectId": "..."}; `screenshot`: take its picture
void inspect_node(std::shared_ptr<CdpClient> cdp, std::string session, Json node, bool screenshot, InspectDone done);
// the first element matching `selector`
void inspect_selector(std::shared_ptr<CdpClient> cdp, std::string session, const std::string& selector, bool screenshot, InspectDone done);

// the expression browser_dom_query evaluates: up to `limit` matches (tag, text, box, attributes, HTML)
std::string dom_query_expression(const std::string& selector, int limit);
// a JavaScript string literal of `text`
std::string js_string(const std::string& text);

// the highlight the picker paints (DevTools' colors)
Json highlight_config();

} // namespace ed::browser
