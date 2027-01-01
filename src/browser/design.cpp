#include "browser/design.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::browser {

namespace {

// what the context block may take (the message's text): the rest is in the HTML file
constexpr size_t kMaxOutline = 14000;
constexpr size_t kMaxMarkdown = 48000;
constexpr size_t kMaxHtml = 1500000;

// The page helper. Visible elements only (a box, not display:none / visibility:hidden), at most
// 4000 per document; counts weighted by how often a value is used (backgrounds by area: the
// page's main colors first).
constexpr const char* kExpression = R"JS((() => {
  const MAX_ELEMENTS = 4000, MAX_OUTLINE = 700, MAX_HTML = 600000, MAX_CSS = 300000;
  const hex2 = (n) => Math.max(0, Math.min(255, Math.round(n))).toString(16).padStart(2, '0');
  const color = (c) => {
    if (!c) return '';
    const m = c.match(/^rgba?\(\s*([\d.]+)[\s,]+([\d.]+)[\s,]+([\d.]+)(?:[\s,/]+([\d.]+%?))?\s*\)$/);
    if (!m) return c;
    let a = m[4] === undefined ? 1 : (m[4].endsWith('%') ? parseFloat(m[4]) / 100 : parseFloat(m[4]));
    if (a === 0) return '';
    return '#' + hex2(+m[1]) + hex2(+m[2]) + hex2(+m[3]) + (a < 1 ? hex2(a * 255) : '');
  };
  const add = (map, key, weight) => { if (key) map.set(key, (map.get(key) || 0) + (weight || 1)); };
  const top = (map, n) => [...map.entries()].sort((a, b) => b[1] - a[1]).slice(0, n).map(([v, c]) => [v, Math.round(c)]);
  const family = (f) => (f || '').split(',')[0].trim().replace(/^["']|["']$/g, '');
  const SEMANTIC = new Set(['header', 'nav', 'main', 'section', 'article', 'aside', 'footer', 'button', 'a', 'input', 'select', 'textarea',
    'img', 'svg', 'video', 'canvas', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'p', 'ul', 'ol', 'li', 'form', 'label', 'table', 'tr', 'td', 'th', 'dialog', 'iframe']);
  const SKIP = new Set(['script', 'style', 'noscript', 'template', 'link', 'meta', 'head', 'title', 'path', 'g', 'defs', 'use', 'symbol', 'clippath', 'lineargradient', 'stop', 'mask']);

  const report = (doc, win) => {
    const maps = { text: new Map(), background: new Map(), border: new Map(), font: new Map(), size: new Map(), weight: new Map(),
      line: new Map(), radius: new Map(), shadow: new Map(), gap: new Map(), padding: new Map() };
    const lines = [];
    let elements = 0;
    const ownText = (el) => {
      let t = '';
      for (const n of el.childNodes) if (n.nodeType === 3) t += n.textContent;
      return t.replace(/\s+/g, ' ').trim();
    };
    const walk = (el, depth) => {
      if (elements >= MAX_ELEMENTS) return;
      const tag = el.tagName.toLowerCase();
      if (SKIP.has(tag)) return;
      let cs;
      try { cs = win.getComputedStyle(el); } catch (e) { return; }
      if (cs.display === 'none' || cs.visibility === 'hidden' || +cs.opacity === 0) return;
      const r = el.getBoundingClientRect();
      const boxed = r.width > 0 && r.height > 0;
      if (!boxed && cs.display !== 'contents') {
        for (const c of el.children) walk(c, depth);
        return;
      }
      ++elements;
      const text = ownText(el);
      const bg = color(cs.backgroundColor);
      const bw = parseFloat(cs.borderTopWidth) || 0;
      const border = bw > 0 && cs.borderTopStyle !== 'none' ? color(cs.borderTopColor) : '';
      const radius = cs.borderRadius && cs.borderRadius !== '0px' ? cs.borderRadius : '';
      const shadow = cs.boxShadow && cs.boxShadow !== 'none' ? cs.boxShadow : '';
      const flex = cs.display.includes('flex'), grid = cs.display.includes('grid');
      const gap = (flex || grid) && cs.gap && cs.gap !== 'normal' && cs.gap !== '0px' ? cs.gap : '';
      const padding = cs.padding && cs.padding !== '0px' ? cs.padding : '';
      if (text) {
        add(maps.text, color(cs.color));
        add(maps.font, family(cs.fontFamily));
        add(maps.size, cs.fontSize);
        add(maps.weight, cs.fontWeight);
        if (cs.lineHeight !== 'normal') add(maps.line, cs.lineHeight);
      }
      if (bg) add(maps.background, bg, Math.max(1, Math.sqrt(r.width * r.height) / 10));
      if (border) add(maps.border, border);
      if (radius) add(maps.radius, radius);
      if (shadow) add(maps.shadow, shadow);
      if (gap) add(maps.gap, gap);
      if (padding) add(maps.padding, padding);
      // the outline: what has a look, a layout or a meaning (plain wrappers are walked through)
      const shown = text || bg || border || shadow || radius || flex || grid || SEMANTIC.has(tag);
      if (shown && lines.length < MAX_OUTLINE) {
        let d = tag;
        if (el.id) d += '#' + el.id;
        const cls = typeof el.className === 'string' ? el.className.trim().split(/\s+/).filter(Boolean) : [];
        if (cls.length) d += '.' + cls.slice(0, 3).join('.') + (cls.length > 3 ? '…' : '');
        d += ' ' + Math.round(r.width) + 'x' + Math.round(r.height);
        if (flex) d += ' flex-' + (cs.flexDirection.startsWith('column') ? 'col' : 'row') + (gap ? ' gap ' + gap : '') +
          (cs.justifyContent !== 'normal' && cs.justifyContent !== 'flex-start' ? ' justify ' + cs.justifyContent : '') +
          (cs.alignItems !== 'normal' && cs.alignItems !== 'stretch' ? ' align ' + cs.alignItems : '');
        if (grid) d += ' grid' + (cs.gridTemplateColumns && cs.gridTemplateColumns !== 'none' ? ' cols ' + cs.gridTemplateColumns.split(' ').length : '') + (gap ? ' gap ' + gap : '');
        if (padding) d += ' pad ' + padding;
        if (bg) d += ' bg ' + bg;
        if (border) d += ' border ' + bw + 'px ' + border;
        if (radius) d += ' radius ' + radius;
        if (shadow) d += ' shadow';
        if (text) d += ' ' + color(cs.color) + ' ' + cs.fontSize + '/' + cs.fontWeight + ' "' + (text.length > 60 ? text.slice(0, 60) + '…' : text) + '"';
        if (tag === 'img') d += ' src ' + (el.getAttribute('src') || '').slice(0, 80);
        if (tag === 'input' || tag === 'textarea') d += ' placeholder "' + (el.getAttribute('placeholder') || '') + '"';
        lines.push('  '.repeat(Math.min(depth, 20)) + d);
      }
      if (tag === 'svg' || tag === 'iframe') return;
      for (const c of el.children) walk(c, shown ? depth + 1 : depth);
      if (el.shadowRoot) for (const c of el.shadowRoot.children) walk(c, shown ? depth + 1 : depth);
    };
    if (doc.body) walk(doc.body, 0);

    // :root's custom properties (the readable stylesheets' declarations), their computed values
    const vars = new Map();
    let css = '';
    const rootStyle = win.getComputedStyle(doc.documentElement);
    const sheets = [...doc.styleSheets, ...(doc.adoptedStyleSheets || [])];
    const visit = (rules, external) => {
      for (const rule of rules) {
        if (rule.style) for (const p of rule.style) if (p.startsWith('--') && vars.size < 300) {
          const v = rootStyle.getPropertyValue(p).trim();
          if (v) vars.set(p, v);
        }
        if (rule.cssRules) visit(rule.cssRules, external);
        else if (external && css.length < MAX_CSS) css += rule.cssText + '\n';
      }
    };
    for (const sheet of sheets) {
      try {
        // a <style> is in the HTML already; a <link>'s and a constructed sheet's rules are not
        visit(sheet.cssRules, !(sheet.ownerNode && sheet.ownerNode.tagName === 'STYLE'));
      } catch (e) { /* cross-origin: its link stays in the HTML */ }
    }
    const fonts = new Set();
    try { for (const f of doc.fonts || []) if (f.status === 'loaded') fonts.add(f.family.replace(/^["']|["']$/g, '')); } catch (e) {}

    // the HTML without scripts; data: pictures and long inline SVG paths cut
    let html = '';
    try {
      const clone = doc.documentElement.cloneNode(true);
      for (const s of clone.querySelectorAll('script, noscript, template')) s.remove();
      for (const i of clone.querySelectorAll('img[src^="data:"], source[srcset^="data:"]')) i.setAttribute(i.tagName === 'IMG' ? 'src' : 'srcset', 'data:…');
      for (const p of clone.querySelectorAll('path[d]')) if (p.getAttribute('d').length > 300) p.setAttribute('d', p.getAttribute('d').slice(0, 300) + '…');
      html = clone.outerHTML;
      if (css) html = html.replace(/<\/head>/i, '<style data-odin-captured="linked and constructed stylesheets">\n' + css + '</style></head>');
      if (html.length > MAX_HTML) html = html.slice(0, MAX_HTML) + '\n<!-- cut: the page is larger -->';
    } catch (e) {}
    const tokens = {};
    for (const k of Object.keys(maps)) tokens[k] = top(maps[k], k === 'shadow' ? 6 : 12);
    return {
      url: doc.location ? doc.location.href : '', title: doc.title || '',
      viewport: [win.innerWidth, win.innerHeight], scroll: [win.scrollX, win.scrollY],
      page: [doc.documentElement.scrollWidth, doc.documentElement.scrollHeight],
      elements, tokens, vars: [...vars.entries()].slice(0, 200), fonts: [...fonts].slice(0, 20),
      outline: lines.join('\n'), cut: elements >= MAX_ELEMENTS, html
    };
  };

  const docs = [];
  const seen = new Set();
  const collect = (doc, win) => {
    if (seen.has(doc) || docs.length >= 12) return;
    seen.add(doc);
    docs.push(report(doc, win));
    for (const f of doc.querySelectorAll('iframe, frame')) {
      try {
        const r = f.getBoundingClientRect();
        if (r.width > 0 && r.height > 0 && f.contentDocument && f.contentWindow) collect(f.contentDocument, f.contentWindow);
      } catch (e) { /* cross-origin: a target of its own */ }
    }
  };
  collect(document, window);
  return { docs };
})())JS";

// "- #111827 ×84, #6b7280 ×30"
std::string list_line(const char* what, const Json& pairs, bool counts = true) {
	if (!pairs.is_array() || pairs.size() == 0) return {};
	std::string out = std::format("- {}: ", what);
	bool first = true;
	for (const Json& p : pairs.items()) {
		const std::string value = p[size_t(0)].as_string();
		if (value.empty()) continue;
		out += (first ? "" : ", ") + value;
		if (counts && p[size_t(1)].as_int() > 1) out += std::format(" \xC3\x97{}", p[size_t(1)].as_int());
		first = false;
	}
	return first ? std::string() : out + "\n";
}

std::string size_text(const Json& pair) {
	if (!pair.is_array() || pair.size() < 2) return {};
	return std::format("{}\xC3\x97{}", pair[size_t(0)].as_int(), pair[size_t(1)].as_int());
}

std::string doc_section(const Json& doc, size_t outline_cap) {
	std::string md;
	const Json& t = doc["tokens"];
	const std::string viewport = size_text(doc["viewport"]), page = size_text(doc["page"]);
	if (!viewport.empty()) md += std::format("Viewport {} CSS px, content {}, {} visible elements{}.\n\n", viewport, page, doc["elements"].as_int(), doc["cut"].as_bool() ? " (read up to there)" : "");
	std::string colors = list_line("text", t["text"]) + list_line("backgrounds (by area)", t["background"]) + list_line("borders", t["border"]);
	if (!colors.empty()) md += "**Colors**\n" + colors + "\n";
	std::string type = list_line("families", t["font"]) + list_line("sizes", t["size"]) + list_line("weights", t["weight"]) + list_line("line heights", t["line"]);
	if (doc["fonts"].is_array() && doc["fonts"].size() > 0) {
		std::string loaded;
		for (const Json& f : doc["fonts"].items()) loaded += (loaded.empty() ? "" : ", ") + f.as_string();
		type += "- web fonts loaded: " + loaded + "\n";
	}
	if (!type.empty()) md += "**Type**\n" + type + "\n";
	std::string shape = list_line("radii", t["radius"]) + list_line("gaps", t["gap"]) + list_line("paddings", t["padding"]);
	if (t["shadow"].is_array())
		for (const Json& s : t["shadow"].items()) shape += "- shadow: `" + s[size_t(0)].as_string() + "`\n";
	if (!shape.empty()) md += "**Shape and spacing**\n" + shape + "\n";
	if (doc["vars"].is_array() && doc["vars"].size() > 0) {
		md += std::format("**CSS variables** ({})\n```css\n", doc["vars"].size());
		size_t n = 0;
		for (const Json& v : doc["vars"].items()) {
			if (++n > 60) {
				md += "/* more in the HTML file */\n";
				break;
			}
			md += v[size_t(0)].as_string() + ": " + v[size_t(1)].as_string() + ";\n";
		}
		md += "```\n\n";
	}
	std::string outline = doc["outline"].as_string();
	if (!outline.empty()) {
		if (outline.size() > outline_cap) {
			size_t cut = outline.rfind('\n', outline_cap);
			outline.resize(cut == std::string::npos ? outline_cap : cut);
			outline += "\n\xE2\x80\xA6 (the rest is in the HTML file)";
		}
		md += "**Structure** (tag, size, layout, styles, text)\n```text\n" + outline + "\n```\n\n";
	}
	return md;
}

} // namespace

std::string design_expression() { return kExpression; }

std::vector<Json> design_docs(const std::vector<Json>& results) {
	std::vector<Json> docs;
	for (const Json& r : results)
		if (r["docs"].is_array())
			for (const Json& d : r["docs"].items())
				if (d.is_object() && d["elements"].as_int() > 0) docs.push_back(d);
	return docs;
}

std::string design_markdown(const std::vector<Json>& docs, const std::string& token, const std::string& html_path) {
	if (docs.empty()) return {};
	const Json& main = docs.front();
	const std::string title = main["title"].as_string().empty() ? main["url"].as_string() : main["title"].as_string();
	std::string md = std::format("## Design to follow: @{} \xE2\x80\x94 \"{}\"\n{}\n\n", token, title, main["url"].as_string());
	md += "The user points at this page, open in the editor's browser, as the design (a mockup) for what is being built. "
		  "Rebuild its look in the feature, with the project's own stack, components and styling conventions: the same layout, "
		  "colors, type, spacing, radii and shadows; keep the project's own behavior and data. The picture shows how it looks";
	md += html_path.empty() ? ".\n\n" : std::format("; its full HTML and CSS are in @{} (read it for exact values and markup).\n\n", html_path);
	// the page, then its frames (a Claude artifact, a Stitch screen: the design is in one)
	const size_t share = std::max<size_t>(2000, kMaxOutline / docs.size());
	for (size_t i = 0; i < docs.size(); ++i) {
		const Json& d = docs[i];
		if (docs.size() > 1) {
			const std::string name = d["title"].as_string().empty() ? d["url"].as_string() : d["title"].as_string();
			md += i == 0 ? std::format("### The page: {}\n", name) : std::format("### Embedded frame {}: {}\n{}\n", i, name, d["url"].as_string());
		}
		md += doc_section(d, share);
		if (md.size() > kMaxMarkdown) {
			md.resize(kMaxMarkdown);
			md += "\n\xE2\x80\xA6 (cut: the HTML file has the rest)\n";
			break;
		}
	}
	return md;
}

std::string design_html(const std::vector<Json>& docs) {
	std::string out;
	for (size_t i = 0; i < docs.size(); ++i) {
		std::string url = docs[i]["url"].as_string();
		for (size_t p = url.find("--"); p != std::string::npos; p = url.find("--", p)) url.replace(p, 2, "-\\-");
		out += std::format("<!-- {} {}: {} -->\n", i == 0 ? "page" : "frame", i, url);
		out += docs[i]["html"].as_string();
		out += "\n\n";
		if (out.size() > kMaxHtml) {
			out.resize(kMaxHtml);
			out += "\n<!-- cut -->\n";
			break;
		}
	}
	return out;
}

std::string page_token(const std::string& title, const std::string& url) {
	std::string source = title;
	if (source.empty()) {
		source = url;
		if (const size_t sep = source.find("://"); sep != std::string::npos) source = source.substr(sep + 3);
	}
	std::string out;
	for (unsigned char c : source) {
		if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
		else if (!out.empty() && out.back() != '-') out += '-';
		if (out.size() >= 32) break;
	}
	while (!out.empty() && out.back() == '-') out.pop_back();
	return out.empty() ? "page" : out;
}

} // namespace ed::browser
