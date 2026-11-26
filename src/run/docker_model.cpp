#include "run/docker_model.hpp"

#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <set>

namespace ed::run {

namespace {

bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view trim(std::string_view s) {
	while (!s.empty() && space(s.front())) s.remove_prefix(1);
	while (!s.empty() && space(s.back())) s.remove_suffix(1);
	return s;
}

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

bool digits(std::string_view s) {
	return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

int to_int(std::string_view s, int fallback = -1) {
	if (!digits(s) || s.size() > 9) return fallback;
	int n = 0;
	for (char c : s) n = n * 10 + (c - '0');
	return n;
}

// the lines of a text, without their '\r'
template <typename F> void each_line(std::string_view text, F&& f) {
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		std::string_view line = text.substr(start, end - start);
		if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
		f(line);
		start = end + 1;
	}
}

// shell words, quotes taken off
std::vector<std::string> words(std::string_view s) {
	std::vector<std::string> out;
	std::string current;
	bool any = false;
	char quote = 0;
	for (char c : s) {
		if (quote) {
			if (c == quote) quote = 0;
			else current += c;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = c;
			any = true;
			continue;
		}
		if (space(c)) {
			if (any || !current.empty()) out.push_back(std::move(current));
			current.clear();
			any = false;
			continue;
		}
		current += c;
	}
	if (any || !current.empty()) out.push_back(std::move(current));
	return out;
}

// split on && || ; | and newlines outside quotes
std::vector<std::string_view> segments(std::string_view s) {
	std::vector<std::string_view> out;
	size_t start = 0;
	char quote = 0;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		if (quote) {
			if (c == quote) quote = 0;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = c;
			continue;
		}
		size_t cut = 0;
		if ((c == '&' || c == '|') && i + 1 < s.size() && s[i + 1] == c) cut = 2;
		else if (c == ';' || c == '|' || c == '\n') cut = 1;
		if (!cut) continue;
		out.push_back(s.substr(start, i - start));
		i += cut - 1;
		start = i + 1;
	}
	out.push_back(s.substr(start));
	return out;
}

std::string program_name(std::string_view word) {
	const size_t slash = word.find_last_of("/\\");
	if (slash != std::string_view::npos) word.remove_prefix(slash + 1);
	std::string name = lower(word);
	if (name.ends_with(".exe")) name.resize(name.size() - 4);
	return name;
}

bool absolute_path(std::string_view p) {
	if (p.empty()) return false;
	if (p.front() == '/' || p.front() == '\\') return true;
	return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && (p[2] == '/' || p[2] == '\\');
}

std::string join_path(const std::string& base, std::string_view rel) {
	if (base.empty()) return std::string(rel);
	while (rel.starts_with("./")) rel.remove_prefix(2);
	if (rel == ".") return base;
	std::string out = base;
	if (out.back() != '/' && out.back() != '\\') out += '/';
	out.append(rel);
	while (out.size() > 1 && (out.back() == '/' || out.back() == '\\')) out.pop_back();
	return out;
}

std::string member(const Json& j, std::string_view key) {
	const Json& v = j[key];
	if (v.is_string()) return v.as_string();
	if (v.is_number()) return std::format("{}", static_cast<long long>(v.as_number()));
	return {};
}

// the words of a docker command after VAR=value, sudo, time...
size_t skip_prefix(const std::vector<std::string>& args) {
	size_t i = 0;
	while (i < args.size()) {
		const std::string& a = args[i];
		if (!a.empty() && a.find('=') != std::string::npos && a.front() != '-' && a.front() != '=') {
			++i;
			continue;
		}
		if (a == "time" || a == "env" || a == "nice" || a == "sudo" || a == "exec" || a == "command" || a == "nohup") {
			++i;
			continue;
		}
		if (a == "timeout" || a == "gtimeout") {
			i += 2;
			continue;
		}
		break;
	}
	return i;
}

bool takes_value(std::string_view flag, std::initializer_list<std::string_view> with_value) {
	if (flag.find('=') != std::string_view::npos) return false;
	return std::find(with_value.begin(), with_value.end(), flag) != with_value.end();
}

// one segment, already split in words (the prefix left out)
DockerLaunch launch_of(const std::vector<std::string>& args, const std::string& cwd) {
	DockerLaunch out;
	out.cwd = cwd;
	if (args.empty()) return out;
	const std::string program = program_name(args[0]);
	size_t i = 1;
	bool compose = program == "docker-compose";
	if (program != "docker" && !compose) return out;
	if (!compose) {
		// docker's own flags before the verb
		while (i < args.size() && args[i].starts_with("-")) {
			if (takes_value(args[i], { "--context", "-c", "-H", "--host", "--config", "--log-level", "-l", "--tlscacert", "--tlscert", "--tlskey" })) ++i;
			++i;
		}
		if (i >= args.size()) return out;
		const std::string& verb = args[i++];
		if (verb == "build" || (verb == "image" && i < args.size() && args[i] == "build")) {
			out.kind = DockerCommand::Build;
			out.build = true;
			return out;
		}
		if (verb == "buildx") {
			if (i < args.size() && (args[i] == "build" || args[i] == "bake")) {
				out.kind = DockerCommand::Build;
				out.build = true;
			}
			return out;
		}
		if (verb == "run" || (verb == "container" && i < args.size() && args[i] == "run")) {
			if (verb == "container") ++i;
			out.kind = DockerCommand::Run;
			for (; i < args.size(); ++i) {
				const std::string& a = args[i];
				if (a == "--name" && i + 1 < args.size()) out.name = args[++i];
				else if (a.starts_with("--name=")) out.name = a.substr(7);
				else if (takes_value(a, { "-p", "--publish", "-e", "--env", "-v", "--volume", "-w", "--workdir", "-u", "--user", "-l", "--label",
							 "--network", "--net", "--entrypoint", "--env-file", "--mount", "-h", "--hostname", "--platform", "--restart",
							 "-m", "--memory", "--cpus", "--add-host", "--health-cmd", "--pull", "--network-alias", "--log-driver", "--log-opt" })) ++i;
				else if (!a.starts_with("-")) break; // the image: the rest is its command
			}
			return out;
		}
		if (verb == "start" || verb == "restart" || (verb == "container" && i < args.size() && (args[i] == "start" || args[i] == "restart"))) {
			if (verb == "container") ++i;
			out.kind = DockerCommand::Start;
			for (; i < args.size(); ++i) {
				if (takes_value(args[i], { "-t", "--time", "--signal", "-s", "--detach-keys", "--checkpoint", "--checkpoint-dir" })) {
					++i;
					continue;
				}
				if (!args[i].starts_with("-")) out.services.push_back(args[i]);
			}
			return out;
		}
		if (verb != "compose") return out;
		compose = true;
	}
	// docker compose [-f x] [-p name] [--project-directory d] <verb> ...
	out.compose = true;
	while (i < args.size() && args[i].starts_with("-")) {
		const std::string& a = args[i];
		auto value = [&](std::string_view long_name, std::string_view short_name) -> std::optional<std::string> {
			if (a == long_name || (!short_name.empty() && a == short_name)) {
				if (i + 1 < args.size()) return args[++i];
				return std::nullopt;
			}
			const std::string prefix = std::string(long_name) + "=";
			if (a.starts_with(prefix)) return a.substr(prefix.size());
			return std::nullopt;
		};
		if (auto f = value("--file", "-f")) out.files.push_back(*f);
		else if (auto p = value("--project-name", "-p")) out.project = *p;
		else if (auto d = value("--project-directory", "")) out.cwd = absolute_path(*d) ? *d : join_path(cwd, *d);
		else if (takes_value(a, { "--profile", "--env-file", "--ansi", "--progress", "--parallel" })) ++i;
		++i;
	}
	if (i >= args.size()) return out;
	const std::string& verb = args[i++];
	std::vector<std::string> rest(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
	auto services = [&](std::initializer_list<std::string_view> with_value) {
		for (size_t k = 0; k < rest.size(); ++k) {
			if (rest[k] == "--build") out.build = true;
			if (takes_value(rest[k], with_value)) {
				++k;
				continue;
			}
			if (!rest[k].starts_with("-")) out.services.push_back(rest[k]);
		}
	};
	if (verb == "build") {
		out.kind = DockerCommand::Build;
		out.build = true;
		services({ "--build-arg", "--builder", "-m", "--memory", "--ssh" });
	} else if (verb == "up") {
		out.kind = DockerCommand::Up;
		services({ "--scale", "-t", "--timeout", "--wait-timeout", "--pull", "--exit-code-from", "--attach", "--no-attach", "--attach-dependencies" });
	} else if (verb == "start" || verb == "restart") {
		out.kind = DockerCommand::Start;
		services({ "-t", "--timeout" });
	} else if (verb == "run") {
		out.kind = DockerCommand::Run;
		for (size_t k = 0; k < rest.size(); ++k) {
			if (rest[k] == "--build") out.build = true;
			if (rest[k] == "--name" && k + 1 < rest.size()) out.name = rest[++k];
			else if (takes_value(rest[k], { "-e", "--env", "-l", "--label", "-p", "--publish", "-v", "--volume", "-w", "--workdir", "-u", "--user", "--entrypoint" })) ++k;
			else if (!rest[k].starts_with("-")) {
				out.services.push_back(rest[k]);
				break;
			}
		}
	}
	return out;
}

std::vector<DockerLaunch> launches(std::string_view command, const std::string& cwd_in) {
	std::vector<DockerLaunch> out;
	std::string cwd = cwd_in;
	for (std::string_view segment : segments(command)) {
		segment = trim(segment);
		if (segment.empty()) continue;
		std::vector<std::string> args = words(segment);
		const size_t skip = skip_prefix(args);
		if (skip >= args.size()) continue;
		args.erase(args.begin(), args.begin() + static_cast<std::ptrdiff_t>(skip));
		if ((args[0] == "cd" || args[0] == "pushd") && args.size() >= 2) {
			cwd = absolute_path(args[1]) ? args[1] : join_path(cwd, args[1]);
			continue;
		}
		DockerLaunch l = launch_of(args, cwd);
		if (l.kind == DockerCommand::None) continue;
		l.segment = std::string(segment);
		out.push_back(std::move(l));
	}
	return out;
}

// a host path docker reports for a bind mount, as the host sees it
std::string host_side(std::string source) {
	// Docker Desktop on Windows: /run/desktop/mnt/host/c/Users/x -> C:/Users/x
	for (std::string_view prefix : { "/run/desktop/mnt/host/", "/mnt/host/" }) {
		if (source.starts_with(prefix) && source.size() > prefix.size() &&
			(source.size() == prefix.size() + 1 || source[prefix.size() + 1] == '/')) {
			const char drive = static_cast<char>(std::toupper(static_cast<unsigned char>(source[prefix.size()])));
			return std::string(1, drive) + ":" + (source.size() > prefix.size() + 1 ? source.substr(prefix.size() + 1) : std::string("/"));
		}
	}
	// Docker Desktop on macOS
	if (source.starts_with("/host_mnt/")) return source.substr(9);
	std::replace(source.begin(), source.end(), '\\', '/');
	return source;
}

// "[api build 4/6] RUN go build" -> stage key "api build", n 4, m 6
bool step_of(std::string_view label, std::string& stage, int& n, int& m) {
	if (!label.starts_with("[")) return false;
	const size_t close = label.find(']');
	if (close == std::string_view::npos) return false;
	std::string_view inside = label.substr(1, close - 1);
	const size_t sp = inside.find_last_of(' ');
	const std::string_view frac = sp == std::string_view::npos ? inside : inside.substr(sp + 1);
	const size_t slash = frac.find('/');
	if (slash == std::string_view::npos) return false;
	n = to_int(frac.substr(0, slash));
	m = to_int(frac.substr(slash + 1));
	if (n <= 0 || m <= 0) return false;
	stage = sp == std::string_view::npos ? std::string() : std::string(inside.substr(0, sp));
	return true;
}

// "0.512 text" (BuildKit's seconds before a step's line) -> "text"
std::string_view without_seconds(std::string_view s) {
	size_t i = 0;
	while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
	if (i > 0 && i < s.size() && s[i] == ' ' && s.substr(0, i).find('.') != std::string_view::npos) return s.substr(i + 1);
	return s;
}

// "Dockerfile:14", "api/Dockerfile.dev:3"
bool dockerfile_ref(std::string_view line, std::string& file, int& n) {
	line = trim(line);
	const size_t colon = line.rfind(':');
	if (colon == std::string_view::npos || colon == 0) return false;
	const std::string_view name = line.substr(0, colon);
	const int at = to_int(line.substr(colon + 1));
	if (at <= 0 || name.find(' ') != std::string_view::npos) return false;
	const std::string base = lower(name.substr(name.find_last_of("/\\") == std::string_view::npos ? 0 : name.find_last_of("/\\") + 1));
	if (base.find("dockerfile") == std::string::npos && !base.ends_with(".dockerfile") && base != "containerfile") return false;
	file = std::string(name);
	n = at;
	return true;
}

} // namespace

int Container::rank() const {
	if (problem()) return 0;
	if (health == "starting") return 1;
	if (state == "running") return 2;
	if (state == "paused") return 3;
	return 4;
}

std::string health_of(std::string_view status) {
	if (status.find("(unhealthy)") != std::string_view::npos) return "unhealthy";
	if (status.find("(healthy)") != std::string_view::npos) return "healthy";
	if (status.find("health: starting") != std::string_view::npos) return "starting";
	return {};
}

int exit_code_of_status(std::string_view status) {
	const size_t at = status.find("Exited (");
	if (at == std::string_view::npos) return -1;
	const size_t from = at + 8, close = status.find(')', from);
	if (close == std::string_view::npos) return -1;
	return to_int(status.substr(from, close - from));
}

void parse_ports(std::string_view ports, std::vector<std::string>& published, std::vector<int>& host_ports) {
	size_t start = 0;
	while (start < ports.size()) {
		size_t end = ports.find(',', start);
		if (end == std::string_view::npos) end = ports.size();
		const std::string_view item = trim(ports.substr(start, end - start));
		start = end + 1;
		const size_t arrow = item.find("->");
		if (arrow == std::string_view::npos) continue;
		std::string_view host = item.substr(0, arrow);
		if (const size_t colon = host.rfind(':'); colon != std::string_view::npos) host.remove_prefix(colon + 1);
		const std::string shown = std::format("{}->{}", host, item.substr(arrow + 2));
		if (std::find(published.begin(), published.end(), shown) != published.end()) continue;
		published.push_back(shown);
		// "8000-8001": the first one
		const std::string_view first = host.substr(0, host.find('-'));
		if (const int p = to_int(first); p > 0 && std::find(host_ports.begin(), host_ports.end(), p) == host_ports.end()) host_ports.push_back(p);
	}
}

std::map<std::string, std::string> parse_labels(std::string_view labels) {
	std::map<std::string, std::string> out;
	std::string last;
	size_t start = 0;
	while (start <= labels.size() && !labels.empty()) {
		size_t end = labels.find(',', start);
		if (end == std::string_view::npos) end = labels.size();
		const std::string_view item = labels.substr(start, end - start);
		const size_t eq = item.find('=');
		if (eq == std::string_view::npos || eq == 0) {
			// a value that held a ',' (config_files=a.yml,b.yml)
			if (!last.empty()) out[last] += "," + std::string(item);
		} else {
			last = std::string(item.substr(0, eq));
			out[last] = std::string(item.substr(eq + 1));
		}
		start = end + 1;
		if (end == labels.size()) break;
	}
	return out;
}

std::vector<Container> parse_docker_ps(std::string_view output) {
	std::vector<Container> out;
	each_line(output, [&](std::string_view line) {
		line = trim(line);
		if (!line.starts_with("{")) return;
		const auto j = Json::parse(line);
		if (!j || !j->is_object()) return;
		Container c;
		c.id = member(*j, "ID");
		c.name = member(*j, "Names");
		if (const size_t comma = c.name.find(','); comma != std::string::npos) c.name.resize(comma);
		c.image = member(*j, "Image");
		c.status = member(*j, "Status");
		c.state = lower(member(*j, "State"));
		if (c.state.empty()) c.state = c.status.starts_with("Up") ? "running" : c.status.starts_with("Exited") ? "exited" : "created";
		c.health = health_of(c.status);
		c.running_for = member(*j, "RunningFor");
		c.exit_code = exit_code_of_status(c.status);
		parse_ports(member(*j, "Ports"), c.ports, c.host_ports);
		c.labels = parse_labels(member(*j, "Labels"));
		if (const auto it = c.labels.find("com.docker.compose.project"); it != c.labels.end()) c.project = it->second;
		if (const auto it = c.labels.find("com.docker.compose.project.working_dir"); it != c.labels.end()) c.project_dir = it->second;
		if (const auto it = c.labels.find("com.docker.compose.service"); it != c.labels.end()) c.service = it->second;
		if (c.id.empty() && c.name.empty()) return;
		out.push_back(std::move(c));
	});
	return out;
}

std::vector<ContainerStats> parse_docker_stats(std::string_view output) {
	std::vector<ContainerStats> out;
	each_line(output, [&](std::string_view line) {
		line = trim(line);
		if (!line.starts_with("{")) return;
		const auto j = Json::parse(line);
		if (!j || !j->is_object()) return;
		ContainerStats s;
		s.id = member(*j, "ID");
		s.name = member(*j, "Name");
		s.cpu = member(*j, "CPUPerc");
		s.memory = member(*j, "MemUsage");
		s.memory_percent = member(*j, "MemPerc");
		if (s.name == "--") return; // a container that stopped while it was read
		out.push_back(std::move(s));
	});
	return out;
}

std::optional<DockerEvent> parse_docker_event(std::string_view line) {
	line = trim(line);
	if (!line.starts_with("{")) return std::nullopt;
	const auto j = Json::parse(line);
	if (!j || !j->is_object()) return std::nullopt;
	DockerEvent e;
	e.type = member(*j, "Type");
	e.action = member(*j, "Action");
	if (e.action.empty()) e.action = member(*j, "status");
	const Json& actor = (*j)["Actor"];
	e.id = member(actor, "ID");
	if (e.id.empty()) e.id = member(*j, "id");
	const Json& attributes = actor["Attributes"];
	e.name = member(attributes, "name");
	e.project = member(attributes, "com.docker.compose.project");
	if (const std::string code = member(attributes, "exitCode"); !code.empty()) e.exit_code = to_int(code);
	// "health_status: healthy"
	if (e.action.starts_with("health_status")) {
		const size_t colon = e.action.find(':');
		if (colon != std::string::npos) e.health = std::string(trim(std::string_view(e.action).substr(colon + 1)));
		e.action = "health_status";
	}
	if (e.type.empty() && !e.id.empty()) e.type = "container";
	return e;
}

bool changes_list(const DockerEvent& e) {
	if (e.type != "container") return false;
	for (std::string_view a : { "create", "start", "restart", "die", "stop", "pause", "unpause", "destroy", "rename", "health_status", "oom" }) {
		if (e.action == a) return true;
	}
	return false;
}

std::vector<Volume> parse_inspect_mounts(std::string_view json) {
	std::vector<Volume> out;
	const auto j = Json::parse(json);
	if (!j) return out;
	auto take = [&](const Json& container) {
		for (const Json& m : container["Mounts"].items()) {
			const std::string type = member(m, "Type");
			if (!type.empty() && type != "bind") continue; // a named volume's folder is docker's own
			std::string source = member(m, "Source");
			std::string destination = member(m, "Destination");
			if (source.empty() || destination.empty()) continue;
			out.push_back({ host_side(std::move(source)), std::move(destination) });
		}
	};
	if (j->is_array()) {
		for (const Json& c : j->items()) take(c);
	} else {
		take(*j);
	}
	return out;
}

DockerLaunch docker_launch(std::string_view command, const std::string& cwd) {
	bool built = false;
	for (DockerLaunch& l : launches(command, cwd)) {
		if (l.kind == DockerCommand::Build) {
			built = true;
			continue;
		}
		l.build = l.build || built;
		return std::move(l);
	}
	return {};
}

DockerCommand docker_command_kind(std::string_view command) {
	DockerCommand first = DockerCommand::None;
	for (const DockerLaunch& l : launches(command, {})) {
		if (l.build) return DockerCommand::Build;
		if (first == DockerCommand::None) first = l.kind;
	}
	return first;
}

std::string compose_project_name(std::string_view folder) {
	while (!folder.empty() && (folder.back() == '/' || folder.back() == '\\')) folder.remove_suffix(1);
	if (const size_t slash = folder.find_last_of("/\\"); slash != std::string_view::npos) folder.remove_prefix(slash + 1);
	std::string out;
	for (char c : folder) {
		const char l = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if (std::isalnum(static_cast<unsigned char>(l)) || l == '_' || l == '-') out += l;
	}
	return out;
}

BuildProgress parse_build_progress(std::string_view output) {
	BuildProgress p;
	struct Step {
		std::string label;
		bool done = false, cached = false, error = false;
		std::vector<std::string> lines; // its own output, the end of it
	};
	std::vector<Step> steps;
	std::map<std::string, int> stage_total;
	std::map<std::string, size_t> by_vertex; // "#7" -> its step
	auto step_named = [&](const std::string& label) -> Step* {
		for (Step& s : steps) {
			if (s.label == label) return &s;
		}
		std::string stage;
		int n = 0, m = 0;
		if (!step_of(label, stage, n, m)) return nullptr;
		stage_total[stage] = std::max(stage_total[stage], m);
		steps.push_back({ label });
		return &steps.back();
	};
	// the legacy builder
	int legacy_step = 0, legacy_total = 0, legacy_cached = 0;
	std::string legacy_current;
	std::vector<std::string> legacy_lines;
	bool legacy_failed = false;
	// BuildKit's error block and failed to solve
	bool in_block = false, block_seen = false;
	std::vector<std::string> block;
	std::string solve_error;

	each_line(output, [&](std::string_view raw) {
		std::string_view line = trim(raw);
		if (line.empty()) return;
		// "------" around " > [build 6/6] RUN ...:" and the step's last lines
		if (line.starts_with("------")) {
			if (in_block) {
				in_block = false;
				block_seen = true;
			} else if (!block_seen) {
				in_block = true;
				block.clear();
			}
			return;
		}
		if (in_block) {
			if (line.starts_with("> ")) {
				std::string label(trim(line.substr(2)));
				if (label.ends_with(":")) label.pop_back();
				if (p.failed_step.empty()) p.failed_step = label;
			} else {
				block.emplace_back(without_seconds(line));
			}
			return;
		}
		std::string file;
		int at = 0;
		if (p.dockerfile.empty() && dockerfile_ref(line, file, at)) {
			p.dockerfile = file;
			p.dockerfile_line = at;
			p.docker = true;
			return;
		}
		if (const size_t solve = line.find("failed to solve:"); solve != std::string_view::npos) {
			solve_error = std::string(trim(line.substr(solve + 16)));
			p.failed = true;
			p.docker = true;
			return;
		}
		// BuildKit plain: "#7 [build 4/6] RUN x", "#7 CACHED", "#7 DONE 1.2s", "#7 ERROR: ...", "#7 0.51 out"
		if (line.size() > 1 && line[0] == '#' && std::isdigit(static_cast<unsigned char>(line[1]))) {
			size_t sp = line.find(' ');
			const std::string vertex(line.substr(0, sp));
			std::string_view rest = sp == std::string_view::npos ? std::string_view() : trim(line.substr(sp + 1));
			p.docker = true;
			if (rest.starts_with("[")) {
				if (Step* s = step_named(std::string(rest))) by_vertex[vertex] = static_cast<size_t>(s - steps.data());
				return;
			}
			const auto it = by_vertex.find(vertex);
			if (it == by_vertex.end()) return;
			Step& s = steps[it->second];
			if (rest == "CACHED") s.done = s.cached = true;
			else if (rest.starts_with("DONE")) s.done = true;
			else if (rest.starts_with("ERROR")) {
				s.error = true;
				std::string_view message = rest.substr(5);
				if (message.starts_with(":")) message.remove_prefix(1);
				s.lines.emplace_back(trim(message));
			} else if (rest.starts_with("CANCELED")) {
				s.done = true;
			} else {
				s.lines.emplace_back(without_seconds(rest));
				if (s.lines.size() > 40) s.lines.erase(s.lines.begin());
			}
			return;
		}
		// BuildKit tty: "=> CACHED [build 2/6] WORKDIR /app  0.0s", "=> ERROR [build 6/6] RUN x  0.5s"
		if (line.starts_with("=> ")) {
			std::string_view rest = trim(line.substr(3));
			bool cached = false, error = false;
			if (rest.starts_with("CACHED ")) {
				cached = true;
				rest = trim(rest.substr(7));
			} else if (rest.starts_with("ERROR ")) {
				error = true;
				rest = trim(rest.substr(6));
			}
			if (!rest.starts_with("[")) return;
			// the time at the end
			std::string label(rest);
			const size_t last = label.find_last_of(' ');
			const bool timed = last != std::string::npos && label.ends_with("s") && label.find_first_not_of("0123456789.", last + 1) == label.size() - 1;
			if (timed) label = std::string(trim(std::string_view(label).substr(0, last)));
			p.docker = true;
			if (Step* s = step_named(label)) {
				s->cached = s->cached || cached;
				s->error = s->error || error;
				s->done = s->done || cached || (timed && !error);
			}
			return;
		}
		// the legacy builder: "Step 3/9 : RUN x", " ---> Using cache", "The command ... returned a non-zero code: 1"
		if (line.starts_with("Step ")) {
			const size_t colon = line.find(" : ");
			const std::string_view frac = line.substr(5, colon == std::string_view::npos ? std::string_view::npos : colon - 5);
			const size_t slash = frac.find('/');
			if (slash != std::string_view::npos && to_int(frac.substr(0, slash)) > 0) {
				legacy_step = to_int(frac.substr(0, slash));
				legacy_total = std::max(legacy_total, to_int(frac.substr(slash + 1), 0));
				legacy_current = colon == std::string_view::npos ? std::string() : std::string(line.substr(colon + 3));
				legacy_lines.clear();
				p.docker = true;
				return;
			}
		}
		if (legacy_step > 0) {
			if (line == "---> Using cache") ++legacy_cached;
			else if (line.find("returned a non-zero code") != std::string_view::npos) {
				legacy_failed = true;
				solve_error = std::string(line);
			} else if (!line.starts_with("--->")) {
				legacy_lines.emplace_back(line);
				if (legacy_lines.size() > 40) legacy_lines.erase(legacy_lines.begin());
			}
		}
	});

	if (!steps.empty()) {
		for (const auto& [stage, total] : stage_total) p.total += total;
		for (const Step& s : steps) {
			if (s.done) ++p.step;
			if (s.cached) ++p.cached;
			if (s.error) {
				p.failed = true;
				if (p.failed_step.empty()) p.failed_step = s.label;
			}
		}
		for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
			if (!it->done && !it->error) {
				p.current = it->label;
				break;
			}
		}
	} else if (legacy_step > 0) {
		p.step = legacy_failed ? legacy_step - 1 : legacy_step;
		p.total = legacy_total;
		p.cached = legacy_cached;
		p.current = legacy_current;
		if (legacy_failed) {
			p.failed = true;
			p.failed_step = std::format("Step {}/{} : {}", legacy_step, legacy_total, legacy_current);
			block = legacy_lines;
		}
	}
	// the inner error: the error block, else the failed step's own last lines
	std::vector<std::string> inner = block;
	if (inner.empty()) {
		for (const Step& s : steps) {
			if (s.error && s.label == p.failed_step) inner = s.lines;
		}
	}
	if (inner.size() > 12) inner.erase(inner.begin(), inner.end() - 12);
	for (const std::string& l : inner) {
		if (l.empty()) continue;
		p.error += l;
		p.error += '\n';
	}
	if (!solve_error.empty()) p.error += solve_error;
	while (!p.error.empty() && p.error.back() == '\n') p.error.pop_back();
	if (p.failed && p.step > 0 && !p.failed_step.empty() && p.current == p.failed_step) p.current.clear();
	return p;
}

std::string BuildProgress::summary() const {
	std::string out;
	if (total > 0) out = std::format("step {}/{}", std::min(step + (failed || current.empty() ? 0 : 1), total), total);
	else out = "building";
	if (cached > 0) out += std::format(" \xC2\xB7 cached {}", cached);
	return out;
}

std::string group_summary(std::string_view name, const std::vector<const Container*>& containers) {
	int healthy = 0, up = 0, starting = 0, unhealthy = 0, restarting = 0, failed = 0, stopped = 0;
	for (const Container* c : containers) {
		if (c->state == "restarting") ++restarting;
		else if (c->state == "running" || c->state == "paused") {
			if (c->health == "healthy") ++healthy;
			else if (c->health == "unhealthy") ++unhealthy;
			else if (c->health == "starting") ++starting;
			else ++up;
		} else if (c->state == "dead" || (c->state == "exited" && c->exit_code > 0)) ++failed;
		else ++stopped;
	}
	std::string out = std::format("{} ({})", name, containers.size());
	auto add = [&](int n, std::string_view what) {
		if (n > 0) out += std::format(" \xC2\xB7 {} {}", n, what);
	};
	add(healthy, "healthy");
	add(up, "up");
	add(starting, "starting");
	add(unhealthy, "unhealthy");
	add(restarting, "restarting");
	add(failed, "failed");
	add(stopped, "stopped");
	return out;
}

} // namespace ed::run
