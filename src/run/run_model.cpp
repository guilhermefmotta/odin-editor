#include "run/run_model.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <regex>

namespace ed::run {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
	return s;
}

std::string generic(const fs::path& p) { return p.generic_string(); }

bool contains(std::string_view text, std::string_view what) { return text.find(what) != std::string_view::npos; }

// ---------------------------------------------------------------------------
//  YAML subset
// ---------------------------------------------------------------------------

struct YLine {
	int indent = 0;
	std::string text;
};

// a '#' that starts a comment: at the start or after a space, outside quotes
std::string strip_comment(std::string_view s) {
	char quote = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (quote) {
			if (c == quote) quote = 0;
			continue;
		}
		if (c == '"' || c == '\'') {
			if (i == 0 || s[i - 1] == ' ' || s[i - 1] == ':' || s[i - 1] == '-' || s[i - 1] == '[' || s[i - 1] == ',') quote = c;
			continue;
		}
		if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) return std::string(s.substr(0, i));
	}
	return std::string(s);
}

std::string unquote(std::string_view s) {
	s = trim(s);
	if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
		std::string out;
		const char q = s.front();
		for (size_t i = 1; i + 1 < s.size(); ++i) {
			if (q == '"' && s[i] == '\\' && i + 2 < s.size()) {
				++i;
				out += s[i] == 'n' ? '\n' : s[i] == 't' ? '\t' : s[i];
			} else if (q == '\'' && s[i] == '\'' && i + 2 < s.size() && s[i + 1] == '\'') {
				out += '\'';
				++i;
			} else {
				out += s[i];
			}
		}
		return out;
	}
	return std::string(s);
}

// "[a, b]" -> ["a","b"]; "{}" -> {}; else a string
Json scalar(std::string_view raw) {
	raw = trim(raw);
	if (raw.size() >= 2 && raw.front() == '[' && raw.back() == ']') {
		Json list = Json::array();
		std::string_view inner = raw.substr(1, raw.size() - 2);
		std::string item;
		char quote = 0;
		for (char c : inner) {
			if (quote) {
				item += c;
				if (c == quote) quote = 0;
				continue;
			}
			if (c == '"' || c == '\'') {
				quote = c;
				item += c;
				continue;
			}
			if (c == ',') {
				if (!trim(item).empty()) list.push(unquote(item));
				item.clear();
				continue;
			}
			item += c;
		}
		if (!trim(item).empty()) list.push(unquote(item));
		return list;
	}
	if (raw == "{}") return Json::object();
	if (raw.size() >= 2 && raw.front() == '{' && raw.back() == '}') {
		// {a: 1, b: 2}
		Json obj = Json::object();
		std::string_view inner = raw.substr(1, raw.size() - 2);
		size_t start = 0;
		while (start <= inner.size()) {
			size_t comma = inner.find(',', start);
			if (comma == std::string_view::npos) comma = inner.size();
			const std::string_view pair = trim(inner.substr(start, comma - start));
			if (const size_t colon = pair.find(':'); colon != std::string_view::npos)
				obj.set(unquote(pair.substr(0, colon)), Json(unquote(pair.substr(colon + 1))));
			start = comma + 1;
		}
		return obj;
	}
	if (raw == "~" || raw == "null") return Json();
	return Json(unquote(raw));
}

// "key: value" -> (key, value); a ':' followed by a space or the end, outside quotes
bool split_key(std::string_view s, std::string& key, std::string_view& value) {
	char quote = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (quote) {
			if (c == quote) quote = 0;
			continue;
		}
		if ((c == '"' || c == '\'') && i == 0) {
			quote = c;
			continue;
		}
		if (c == ':' && (i + 1 == s.size() || s[i + 1] == ' ' || s[i + 1] == '\t')) {
			key = unquote(s.substr(0, i));
			value = trim(s.substr(i + 1));
			return !key.empty();
		}
	}
	return false;
}

bool is_item(const std::string& t) { return t == "-" || t.starts_with("- "); }

class YamlParser {
public:
	explicit YamlParser(std::vector<YLine> lines) : lines_(std::move(lines)) {}
	Json parse() {
		if (lines_.empty()) return Json::object();
		return node(lines_.front().indent);
	}

private:
	Json node(int indent) {
		if (i_ >= lines_.size()) return Json();
		if (is_item(lines_[i_].text)) return list(lines_[i_].indent);
		return map(indent);
	}
	Json list(int indent) {
		Json out = Json::array();
		while (i_ < lines_.size() && lines_[i_].indent == indent && is_item(lines_[i_].text)) {
			std::string rest = lines_[i_].text.size() > 1 ? std::string(trim(std::string_view(lines_[i_].text).substr(1))) : std::string();
			if (rest.empty()) {
				++i_;
				if (i_ < lines_.size() && lines_[i_].indent > indent) out.push(node(lines_[i_].indent));
				else out.push(Json());
				continue;
			}
			std::string key;
			std::string_view value;
			if (split_key(rest, key, value) && !rest.starts_with("\"") && !rest.starts_with("'")) {
				// "- key: value": a map whose keys line up with "key"
				const int inner = indent + static_cast<int>(lines_[i_].text.size() - rest.size());
				lines_[i_].indent = inner;
				lines_[i_].text = rest;
				out.push(map(inner));
				continue;
			}
			out.push(scalar(rest));
			++i_;
		}
		return out;
	}
	Json map(int indent) {
		Json out = Json::object();
		while (i_ < lines_.size() && lines_[i_].indent == indent && !is_item(lines_[i_].text)) {
			std::string key;
			std::string_view value;
			const std::string text = lines_[i_].text;
			if (!split_key(text, key, value)) {
				++i_; // not "key: value": skipped
				continue;
			}
			++i_;
			if (value.empty() || value == "|" || value == ">" || value == "|-" || value == ">-") {
				const bool block = !value.empty();
				if (i_ < lines_.size() && (lines_[i_].indent > indent || (lines_[i_].indent == indent && is_item(lines_[i_].text)))) {
					if (block) {
						// a multi-line scalar: its lines joined
						std::string joined;
						while (i_ < lines_.size() && lines_[i_].indent > indent) {
							if (!joined.empty()) joined += value.starts_with("|") ? "\n" : " ";
							joined += lines_[i_].text;
							++i_;
						}
						out.set(key, Json(joined));
					} else {
						out.set(key, node(lines_[i_].indent));
					}
				} else {
					out.set(key, block ? Json(std::string()) : Json());
				}
			} else if (value.starts_with("&") || value.starts_with("*") || value.starts_with("!")) {
				// anchors, aliases, tags: what follows them, or nothing
				const size_t space = value.find(' ');
				if (space == std::string_view::npos) {
					if (i_ < lines_.size() && lines_[i_].indent > indent) out.set(key, node(lines_[i_].indent));
					else out.set(key, Json());
				} else {
					out.set(key, scalar(value.substr(space + 1)));
				}
			} else {
				out.set(key, scalar(value));
			}
		}
		// deeper lines that belong to nothing: skipped
		while (i_ < lines_.size() && lines_[i_].indent > indent) ++i_;
		return out;
	}

	std::vector<YLine> lines_;
	size_t i_ = 0;
};

// ---------------------------------------------------------------------------
//  Compose
// ---------------------------------------------------------------------------

std::string to_text(const Json& v) {
	if (v.is_string()) return v.as_string();
	if (v.is_number()) {
		const double d = v.as_number();
		if (d == static_cast<double>(static_cast<long long>(d))) return std::to_string(static_cast<long long>(d));
		return std::format("{}", d);
	}
	return {};
}

std::string resolve_host(std::string host, const fs::path& folder) {
	if (host.starts_with("~/")) {
		const char* h = std::getenv("HOME");
		if (!h) h = std::getenv("USERPROFILE");
		if (h) host = generic(fs::path(h) / host.substr(2));
	} else if (!fs::path(host).is_absolute()) {
		host = generic((folder / host).lexically_normal());
	}
	while (host.size() > 1 && host.back() == '/') host.pop_back();
	return host;
}

// "./src:/app:ro", "C:\\src:/app", "data:/var/lib" (a named volume: no host path)
std::optional<Volume> short_volume(std::string_view spec, const fs::path& folder) {
	spec = trim(spec);
	size_t from = 0;
	if (spec.size() > 2 && std::isalpha(static_cast<unsigned char>(spec[0])) && spec[1] == ':' && (spec[2] == '\\' || spec[2] == '/')) from = 2;
	const size_t colon = spec.find(':', from);
	if (colon == std::string_view::npos) return std::nullopt; // an anonymous volume
	std::string host(spec.substr(0, colon));
	std::string_view rest = spec.substr(colon + 1);
	const size_t mode = rest.find(':');
	std::string container(rest.substr(0, mode));
	// a named volume ("data") has no '/', '.', '~' or drive
	const bool path = host.starts_with(".") || host.starts_with("/") || host.starts_with("~") || from == 2 || host.find('/') != std::string::npos;
	if (!path || container.empty()) return std::nullopt;
	return Volume{ resolve_host(host, folder), container };
}

void merge_into(Json& base, const Json& over) {
	if (!over.is_object()) return;
	for (const auto& [key, value] : over.members()) {
		if (value.is_object() && base[key].is_object()) {
			Json merged = base[key];
			merge_into(merged, value);
			base.set(key, std::move(merged));
		} else if (value.is_array() && base[key].is_array()) {
			Json merged = base[key];
			for (const Json& item : value.items()) merged.push(item);
			base.set(key, std::move(merged));
		} else {
			base.set(key, value);
		}
	}
}

const std::array<std::string_view, 4> kComposeNames = { "compose.yaml", "compose.yml", "docker-compose.yml", "docker-compose.yaml" };
const std::array<std::string_view, 4> kOverrideNames = { "compose.override.yaml", "compose.override.yml", "docker-compose.override.yml",
	"docker-compose.override.yaml" };

bool skip_dir(std::string_view name) {
	static const std::array<std::string_view, 16> skipped = { ".git", "node_modules", "vendor", "target", "build", "dist", "out", ".idea",
		".gradle", ".vscode", ".cache", "__pycache__", ".venv", "venv", "bin", "obj" };
	if (name.starts_with(".") && name != ".") return true;
	return std::find(skipped.begin(), skipped.end(), name) != skipped.end();
}

bool has_entry(const std::vector<std::pair<std::string, bool>>& entries, std::string_view name, bool dir) {
	return std::any_of(entries.begin(), entries.end(), [&](const auto& e) { return e.first == name && e.second == dir; });
}

// a Go file of package main with func main
bool go_main(const fs::path& dir, const std::vector<std::pair<std::string, bool>>& entries, const ReadFile& read) {
	std::vector<std::string> files;
	if (has_entry(entries, "main.go", false)) files.push_back("main.go");
	for (const auto& [name, is_dir] : entries) {
		if (!is_dir && name.ends_with(".go") && !name.ends_with("_test.go") && name != "main.go") files.push_back(name);
	}
	for (size_t i = 0; i < files.size() && i < 12; ++i) {
		const auto text = read(dir / files[i]);
		if (!text) continue;
		static const std::regex package_main(R"((^|\n)\s*package\s+main\b)");
		if (std::regex_search(*text, package_main)) return contains(*text, "func main(");
		return false; // one file tells the package
	}
	return false;
}

fs::path find_up(const fs::path& from, const fs::path& stop, std::string_view name, const ListDir& list) {
	fs::path dir = from;
	for (int i = 0; i < 6; ++i) {
		if (has_entry(list(dir), name, false)) return dir / name;
		if (dir == stop || !dir.has_parent_path() || dir.parent_path() == dir) break;
		dir = dir.parent_path();
	}
	return {};
}

std::string rel_of(const fs::path& path, const fs::path& base) {
	std::string r = generic(path.lexically_relative(base));
	return r.empty() || r == "." ? std::string(".") : r;
}

} // namespace

Json parse_yaml(std::string_view text) {
	std::vector<YLine> lines;
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		std::string raw = strip_comment(text.substr(start, end - start));
		start = end + 1;
		int indent = 0;
		while (static_cast<size_t>(indent) < raw.size() && (raw[static_cast<size_t>(indent)] == ' ' || raw[static_cast<size_t>(indent)] == '\t')) ++indent;
		const std::string_view body = trim(std::string_view(raw).substr(static_cast<size_t>(indent)));
		if (body.empty() || body == "---" || body == "...") {
			if (end == text.size()) break;
			continue;
		}
		lines.push_back({ indent, std::string(body) });
		if (end == text.size()) break;
	}
	return YamlParser(std::move(lines)).parse();
}

std::vector<ComposeService> compose_services(const Json& config, const fs::path& folder) {
	std::vector<ComposeService> out;
	for (const auto& [name, s] : config["services"].members()) {
		ComposeService svc;
		svc.name = name;
		svc.image = to_text(s["image"]);
		svc.build = s["build"].is_string() ? s["build"].as_string() : to_text(s["build"]["context"]);
		for (const Json& p : s["ports"].items()) {
			if (p.is_object()) {
				const std::string published = to_text(p["published"]), target = to_text(p["target"]);
				svc.ports.push_back(published.empty() ? target : published + ":" + target);
			} else if (const std::string text = to_text(p); !text.empty()) {
				svc.ports.push_back(text);
			}
		}
		for (const Json& v : s["volumes"].items()) {
			if (v.is_object()) {
				if (v["type"].as_string() == "volume" || v["source"].as_string().empty()) continue;
				svc.volumes.push_back({ resolve_host(v["source"].as_string(), folder), v["target"].as_string() });
			} else if (auto vol = short_volume(to_text(v), folder)) {
				svc.volumes.push_back(*vol);
			}
		}
		if (s["depends_on"].is_array()) {
			for (const Json& d : s["depends_on"].items()) svc.depends_on.push_back(to_text(d));
		} else {
			for (const auto& [dep, ignored] : s["depends_on"].members()) svc.depends_on.push_back(dep);
		}
		const Json& health = s["healthcheck"];
		svc.healthcheck = health.is_object() && to_text(health["disable"]) != "true" && !health["disable"].as_bool();
		out.push_back(std::move(svc));
	}
	return out;
}

std::vector<ComposeService> compose_services_from_yaml(const std::vector<std::string>& texts, const fs::path& folder) {
	Json merged = Json::object();
	for (const std::string& text : texts) merge_into(merged, parse_yaml(text));
	return compose_services(merged, folder);
}

std::vector<ServiceState> parse_compose_ps(std::string_view output) {
	std::vector<Json> objects;
	if (const auto all = Json::parse(trim(output)); all && all->is_array()) {
		for (const Json& o : all->items()) objects.push_back(o);
	} else {
		size_t start = 0;
		while (start < output.size()) {
			size_t end = output.find('\n', start);
			if (end == std::string_view::npos) end = output.size();
			if (const auto o = Json::parse(trim(output.substr(start, end - start))); o && o->is_object()) objects.push_back(*o);
			start = end + 1;
		}
	}
	std::vector<ServiceState> out;
	for (const Json& o : objects) {
		ServiceState s;
		s.service = o["Service"].as_string();
		s.state = o["State"].as_string();
		s.health = o["Health"].as_string();
		s.exit_code = o["ExitCode"].as_int();
		for (const Json& p : o["Publishers"].items()) {
			const int published = p["PublishedPort"].as_int(), target = p["TargetPort"].as_int();
			if (published <= 0) continue;
			const std::string text = std::format("{}->{}", published, target);
			if (std::find(s.ports.begin(), s.ports.end(), text) == s.ports.end()) s.ports.push_back(text);
		}
		if (!s.service.empty()) out.push_back(std::move(s));
	}
	return out;
}

std::string host_path(std::string_view container_path, const std::vector<Volume>& volumes) {
	const Volume* best = nullptr;
	for (const Volume& v : volumes) {
		std::string_view c = v.container;
		while (c.size() > 1 && c.back() == '/') c.remove_suffix(1);
		if (!container_path.starts_with(c)) continue;
		if (container_path.size() > c.size() && container_path[c.size()] != '/' && c != "/") continue;
		if (!best || c.size() > best->container.size()) best = &v;
	}
	if (!best) return {};
	std::string_view c = best->container;
	while (c.size() > 1 && c.back() == '/') c.remove_suffix(1);
	std::string rest(container_path.substr(c == "/" ? 0 : c.size()));
	if (!rest.empty() && rest.front() != '/') rest.insert(rest.begin(), '/');
	return best->host + rest;
}

std::vector<Target> detect(const fs::path& place, const ListDir& list, const ReadFile& read, const ComposeConfig& docker_config, bool windows) {
	std::vector<Target> out;
	const std::string place_name = place.filename().string();
	auto base = [&](Target::Kind kind) {
		Target t;
		t.kind = kind;
		t.place = place_name;
		t.root = place;
		return t;
	};
	// the place and its folders, two levels down
	std::vector<std::pair<fs::path, std::vector<std::pair<std::string, bool>>>> dirs;
	{
		std::vector<std::pair<fs::path, int>> stack = { { place, 0 } };
		while (!stack.empty() && dirs.size() < 400) {
			auto [dir, depth] = stack.back();
			stack.pop_back();
			auto entries = list(dir);
			std::sort(entries.begin(), entries.end());
			if (depth < 2) {
				for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
					if (it->second && !skip_dir(it->first)) stack.emplace_back(dir / it->first, depth + 1);
				}
			}
			dirs.emplace_back(dir, std::move(entries));
		}
	}

	// Docker Compose
	for (const auto& [dir, entries] : dirs) {
		fs::path file;
		for (std::string_view n : kComposeNames) {
			if (has_entry(entries, n, false)) {
				file = dir / n;
				break;
			}
		}
		if (file.empty()) continue;
		std::vector<fs::path> files = { file };
		for (std::string_view n : kOverrideNames) {
			if (has_entry(entries, n, false)) {
				files.push_back(dir / n);
				break;
			}
		}
		std::vector<ComposeService> services;
		if (docker_config) {
			if (const auto config = docker_config(files)) services = compose_services(*config, dir);
		}
		if (services.empty()) {
			std::vector<std::string> texts;
			for (const fs::path& f : files) {
				if (auto t = read(f)) texts.push_back(std::move(*t));
			}
			services = compose_services_from_yaml(texts, dir);
		}
		if (services.empty()) continue;
		const std::string label = dir == place ? std::string() : rel_of(dir, place) + "/";
		if (services.size() > 1) {
			Target all = base(Target::Kind::ComposeAll);
			all.id = "compose:" + generic(file) + ":*";
			all.name = label + "all services (compose)";
			all.cwd = dir;
			all.compose_files = files;
			for (const ComposeService& s : services) all.volumes.insert(all.volumes.end(), s.volumes.begin(), s.volumes.end());
			out.push_back(std::move(all));
		}
		for (const ComposeService& s : services) {
			Target t = base(Target::Kind::Compose);
			t.id = "compose:" + generic(file) + ":" + s.name;
			t.name = label + s.name;
			t.cwd = dir;
			t.compose_files = files;
			t.service = s.name;
			t.ports = s.ports;
			t.volumes = s.volumes;
			t.depends_on = s.depends_on;
			t.healthcheck = s.healthcheck;
			out.push_back(std::move(t));
		}
	}

	// Go: the main packages of each module
	for (const auto& [module, entries] : dirs) {
		if (!has_entry(entries, "go.mod", false)) continue;
		std::vector<fs::path> mains;
		if (go_main(module, entries, read)) mains.push_back(module);
		for (const auto& [name, is_dir] : entries) {
			if (!is_dir || skip_dir(name)) continue;
			const fs::path sub = module / name;
			const auto sub_entries = list(sub);
			if (name == "cmd") {
				for (const auto& [cmd, cmd_dir] : sub_entries) {
					if (cmd_dir && go_main(sub / cmd, list(sub / cmd), read)) mains.push_back(sub / cmd);
				}
			} else if (go_main(sub, sub_entries, read)) {
				mains.push_back(sub);
			}
		}
		std::vector<std::string> env;
		if (auto text = read(module / ".env")) env = parse_dotenv(*text);
		for (const fs::path& m : mains) {
			Target t = base(Target::Kind::Go);
			std::string rel = rel_of(m, module);
			if (rel != ".") rel = "./" + rel;
			t.id = "go:" + generic(module) + ":" + rel;
			t.name = "go run " + rel + (module == place ? std::string() : " (" + module.filename().string() + ")");
			t.cwd = module;
			t.argv = { "go", "run", rel };
			t.env = env;
			if (m != module) {
				if (auto text = read(m / ".env")) {
					for (std::string& kv : parse_dotenv(*text)) t.env.push_back(std::move(kv));
				}
			}
			out.push_back(std::move(t));
		}
	}

	// Maven (Spring Boot) and Gradle (bootRun / application)
	for (const auto& [dir, entries] : dirs) {
		const std::string label = dir == place ? std::string() : " (" + rel_of(dir, place) + ")";
		if (has_entry(entries, "pom.xml", false)) {
			const auto pom = read(dir / "pom.xml");
			if (pom && contains(*pom, "spring-boot-maven-plugin")) {
				// a module of a multi-module build: its own plugin section, not only the parent's
				const fs::path wrapper = find_up(dir, place, windows ? "mvnw.cmd" : "mvnw", list);
				Target t = base(Target::Kind::Maven);
				t.id = "maven:" + generic(dir);
				if (!wrapper.empty()) {
					t.cwd = wrapper.parent_path();
					t.argv = { generic(wrapper) };
					if (wrapper.parent_path() != dir) {
						t.argv.push_back("-f");
						t.argv.push_back(generic(dir / "pom.xml"));
					}
					t.name = "mvnw spring-boot:run" + label;
				} else {
					t.cwd = dir;
					t.argv = { "mvn" };
					t.name = "mvn spring-boot:run" + label;
				}
				t.argv.push_back("spring-boot:run");
				if (auto text = read(dir / ".env")) t.env = parse_dotenv(*text);
				out.push_back(std::move(t));
			}
		}
		for (std::string_view build_file : { std::string_view("build.gradle.kts"), std::string_view("build.gradle") }) {
			if (!has_entry(entries, build_file, false)) continue;
			const auto text = read(dir / build_file);
			if (!text) break;
			const bool boot = contains(*text, "org.springframework.boot");
			const bool app = contains(*text, "application") && (contains(*text, "mainClass") || contains(*text, "id 'application'") ||
															contains(*text, "id(\"application\")") || contains(*text, "apply plugin: 'application'") ||
															contains(*text, "`application`"));
			if (!boot && !app) break;
			const std::string task = boot ? "bootRun" : "run";
			const fs::path wrapper = find_up(dir, place, windows ? "gradlew.bat" : "gradlew", list);
			Target t = base(Target::Kind::Gradle);
			t.id = "gradle:" + generic(dir) + ":" + task;
			if (!wrapper.empty()) {
				t.cwd = wrapper.parent_path();
				t.argv = { generic(wrapper) };
				if (wrapper.parent_path() != dir) {
					t.argv.push_back("-p");
					t.argv.push_back(generic(dir));
				}
				t.name = "gradlew " + task + label;
			} else {
				t.cwd = dir;
				t.argv = { "gradle" };
				t.name = "gradle " + task + label;
			}
			t.argv.push_back(task);
			if (auto env_text = read(dir / ".env")) t.env = parse_dotenv(*env_text);
			out.push_back(std::move(t));
			break;
		}
	}
	return out;
}

std::vector<std::string> parse_dotenv(std::string_view text) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		std::string_view line = trim(text.substr(start, end - start));
		start = end + 1;
		if (line.empty() || line.front() == '#') continue;
		if (line.starts_with("export ")) line = trim(line.substr(7));
		const size_t eq = line.find('=');
		if (eq == std::string_view::npos || eq == 0) continue;
		const std::string key(trim(line.substr(0, eq)));
		std::string_view value = trim(line.substr(eq + 1));
		std::string v;
		if (!value.empty() && (value.front() == '"' || value.front() == '\'')) v = unquote(value);
		else {
			// "value # comment"
			const size_t hash = value.find(" #");
			v = std::string(trim(value.substr(0, hash)));
		}
		out.push_back(key + "=" + v);
	}
	return out;
}

std::vector<std::string> split_command(std::string_view command) {
	std::vector<std::string> out;
	std::string cur;
	bool any = false;
	char quote = 0;
	for (size_t i = 0; i < command.size(); ++i) {
		const char c = command[i];
		if (quote) {
			if (c == quote) quote = 0;
			else if (c == '\\' && quote == '"' && i + 1 < command.size()) cur += command[++i];
			else cur += c;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = c;
			any = true;
			continue;
		}
		if (c == ' ' || c == '\t') {
			if (any || !cur.empty()) out.push_back(std::move(cur));
			cur.clear();
			any = false;
			continue;
		}
		cur += c;
	}
	if (any || !cur.empty()) out.push_back(std::move(cur));
	return out;
}

std::vector<Target> user_targets(std::string_view toml, const fs::path& base) {
	std::vector<Target> out;
	Target* cur = nullptr;
	std::vector<Target> pending;
	auto strings = [](std::string_view raw) {
		std::vector<std::string> items;
		raw = trim(raw);
		if (raw.size() < 2 || raw.front() != '[') return items;
		const Json list = scalar(raw);
		for (const Json& v : list.items()) items.push_back(v.as_string());
		return items;
	};
	size_t start = 0;
	while (start < toml.size()) {
		size_t end = toml.find('\n', start);
		if (end == std::string_view::npos) end = toml.size();
		std::string_view line = trim(toml.substr(start, end - start));
		start = end + 1;
		if (line.empty() || line.front() == '#') continue;
		if (line.front() == '[') {
			cur = nullptr;
			if (line == "[[run]]") {
				pending.emplace_back();
				cur = &pending.back();
				cur->kind = Target::Kind::User;
				cur->root = base;
				cur->place = base.filename().string();
				cur->cwd = base;
			}
			continue;
		}
		if (!cur) continue;
		const size_t eq = line.find('=');
		if (eq == std::string_view::npos) continue;
		const std::string key(trim(line.substr(0, eq)));
		std::string_view value = trim(line.substr(eq + 1));
		if (const size_t hash = value.find(" #"); hash != std::string_view::npos && value.front() != '"') value = trim(value.substr(0, hash));
		if (key == "name") cur->name = unquote(value);
		else if (key == "command") cur->argv = value.starts_with("[") ? strings(value) : split_command(unquote(value));
		else if (key == "cwd") {
			const fs::path p(unquote(value));
			cur->cwd = p.is_absolute() ? p : (base / p).lexically_normal();
		} else if (key == "env") cur->env = strings(value);
	}
	for (Target& t : pending) {
		if (t.argv.empty()) continue;
		if (t.name.empty()) t.name = t.argv.front();
		t.id = "user:" + generic(t.cwd) + ":" + t.name;
		out.push_back(std::move(t));
	}
	return out;
}

std::vector<LogLocation> log_locations(std::string_view line) {
	std::vector<LogLocation> out;
	const std::string text(line);
	static const std::regex java_frame(R"(\bat\s+([\w$.]+)\(([\w$-]+\.(?:java|kt|scala|groovy)):(\d+)\))");
	static const std::regex file_line(
		R"(((?:[A-Za-z]:)?[\w./\\@+~-]*[\w-]\.(?:go|java|kt|kts|ts|tsx|js|jsx|mjs|py|rs|c|cc|cpp|h|hpp|rb|php|cs|swift|dart|scala|ex|exs|sql)):(\d+)(?::(\d+))?)");
	bool frame = false;
	for (std::sregex_iterator it(text.begin(), text.end(), java_frame), end; it != end; ++it) {
		const std::smatch& m = *it;
		LogLocation loc;
		std::string cls = m[1].str();
		// "com.acme.Handler.handle" -> its class "com.acme.Handler"
		if (const size_t dot = cls.rfind('.'); dot != std::string::npos) cls.resize(dot);
		loc.java_class = cls;
		loc.path = m[2].str();
		loc.line = std::atoi(m[3].str().c_str());
		out.push_back(std::move(loc));
		frame = true;
	}
	if (frame) return out;
	for (std::sregex_iterator it(text.begin(), text.end(), file_line), end; it != end; ++it) {
		const std::smatch& m = *it;
		LogLocation loc;
		loc.path = m[1].str();
		if (loc.path.starts_with("file://")) loc.path.erase(0, 7);
		loc.line = std::atoi(m[2].str().c_str());
		if (m[3].matched) loc.column = std::atoi(m[3].str().c_str());
		if (loc.line <= 0) continue;
		// a URL's host:port is no file ("example.com:8080" has no source extension anyway)
		const size_t at = static_cast<size_t>(m.position(0));
		if (at >= 3 && text.compare(at - 3, 3, "://") == 0) continue;
		out.push_back(std::move(loc));
	}
	return out;
}

std::string java_source_path(const LogLocation& location) {
	if (location.java_class.empty()) return {};
	std::string cls = location.java_class;
	if (const size_t inner = cls.find('$'); inner != std::string::npos) cls.resize(inner);
	const size_t dot = cls.rfind('.');
	if (dot == std::string::npos) return location.path;
	std::string package = cls.substr(0, dot);
	std::replace(package.begin(), package.end(), '.', '/');
	return package + "/" + location.path;
}

std::string without_timestamp(std::string_view line) {
	// "svc-1  | 2026-11-24T18:00:01.123456789Z text"
	size_t prefix = 0;
	if (const size_t bar = line.find(" | "); bar != std::string_view::npos && bar < 64) prefix = bar + 3;
	std::string_view rest = line.substr(prefix);
	if (rest.size() > 20 && std::isdigit(static_cast<unsigned char>(rest[0])) && rest[4] == '-' && rest[7] == '-' && rest[10] == 'T') {
		const size_t space = rest.find(' ');
		if (space != std::string_view::npos && space < 40) return std::string(line.substr(0, prefix)) + std::string(rest.substr(space + 1));
	}
	return std::string(line);
}

} // namespace ed::run
