// Where a link opens (the embedded browser or the system's), the URLs a dev server prints
// ("Local: http://localhost:4200/"), what the URL field makes of typed text, its history
// completion, and a remote workspace's ports mapped to the local ones forwarded to them. Pure.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::browser {

// Settings: "Open links in"
enum class LinkMode { Auto, Internal, External };
enum class LinkTarget { Internal, External };

LinkMode link_mode_from(std::string_view name); // "auto" / "internal" / "external"
const char* link_mode_name(LinkMode mode);

// http(s)://localhost, 127.0.0.1, [::1], 0.0.0.0, *.localhost
bool is_local_url(std::string_view url);
bool is_web_url(std::string_view url);
// Auto: local URLs inside, the rest outside; Mod+click the other way. Not http(s): outside.
LinkTarget route_link(std::string_view url, LinkMode mode, bool mod_click);

// Settings › Browser › "Always open in your browser": sites that open in the system's browser
// (a login the embedded profile does not have, a bot check that never lets a headless browser
// through). "claude.ai" covers its subdomains too.
std::vector<std::string> default_external_sites(); // claude.ai, claude.site
// what the user typed for a site: "https://www.Claude.ai/x" / "*.claude.ai" -> "claude.ai"; "" when not a host
std::string normalize_site(std::string_view text);
// the lower-case host of an http(s) URL ("" when none)
std::string url_host(std::string_view url);
// the URL's host is one of `sites` or under one ("x.claude.ai" under "claude.ai")
bool matches_site(std::string_view url, const std::vector<std::string>& sites);
// a published Claude artifact (claude.ai/public/artifacts/..., claude.site/artifacts/...): no login,
// so it opens inside even though its site is listed (a mockup to pass to the agents with "@")
bool is_public_artifact(std::string_view url);
// route_link, a listed site outside whatever the mode (Mod+click: inside); a published artifact inside

LinkTarget route_link(std::string_view url, LinkMode mode, bool mod_click, const std::vector<std::string>& external_sites);

// A bot check's interstitial (Cloudflare's "Just a moment..." / "Verify you are human", its
// challenge URLs): its title or URL says so
bool is_challenge_page(std::string_view title, std::string_view url);

// the URL a dev server's output line announces (Angular, Vite, Next, Nuxt, Spring Boot, a static
// server), "" when the line announces none. Spring's "Tomcat started on port 8080" -> http://localhost:8080
std::string dev_server_url(std::string_view line);
// a remote workspace: http://localhost:<remote> -> http://localhost:<local> through the forwards
// (remote port, local port); the URL unchanged when its port is not forwarded / not local
std::string rewrite_forwarded(std::string_view url, const std::vector<std::pair<int, int>>& forwards);
// the port of a local URL (80 / 443 by default), 0 when not local
int local_port(std::string_view url);

// what typing in the URL field means: "localhost:4200" -> http://localhost:4200,
// "example.com/x" -> https://example.com/x, words -> a search
std::string normalize_typed_url(std::string_view text);
// history entries starting with / containing `typed` (scheme and www. ignored), newest first
std::vector<std::string> complete_url(const std::vector<std::string>& history, std::string_view typed, size_t max = 8);

// the editor's link router (set by the Browser module): true when it took the link
using LinkHandler = std::function<bool(const std::string& url, bool mod_click)>;
void set_link_handler(LinkHandler handler);
// the chat's and the editor's links come here; false: open it with the system (no router)
bool open_link(const std::string& url, bool mod_click);

} // namespace ed::browser
