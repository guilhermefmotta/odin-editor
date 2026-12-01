#include "remote/devcontainer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <format>

namespace ed::remote::devcontainer {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

uint64_t fnv1a(std::string_view text) {
	uint64_t h = 1469598103934665603ull;
	for (char c : text) {
		h ^= static_cast<unsigned char>(c);
		h *= 1099511628211ull;
	}
	return h;
}

// docker's name alphabet: [a-z0-9][a-z0-9_.-]*
std::string docker_word(std::string_view text) {
	std::string out;
	for (char c : text) {
		const auto u = static_cast<unsigned char>(c);
		if (std::isalnum(u)) out += static_cast<char>(std::tolower(u));
		else if (c == '-' || c == '_' || c == '.') out += c;
		else out += '-';
	}
	while (!out.empty() && !std::isalnum(static_cast<unsigned char>(out.front()))) out.erase(0, 1);
	if (out.size() > 40) out.resize(40);
	return out.empty() ? std::string("workspace") : out;
}

std::vector<std::string> strings_of(const Json& j) {
	std::vector<std::string> out;
	if (j.is_string()) out.push_back(j.as_string());
	for (const Json& item : j.items())
		if (item.is_string()) out.push_back(item.as_string());
	return out;
}

std::vector<std::pair<std::string, std::string>> env_of(const Json& j) {
	std::vector<std::pair<std::string, std::string>> out;
	for (const auto& [k, v] : j.members()) {
		if (v.is_string()) out.emplace_back(k, v.as_string());
		else if (v.is_number() || v.is_bool()) out.emplace_back(k, v.dump());
	}
	return out;
}

Command command_of(const Json& j) {
	Command c;
	if (j.is_string()) {
		if (!trim(j.as_string()).empty()) c.argvs.push_back({ "sh", "-c", j.as_string() });
	} else if (j.is_array()) {
		std::vector<std::string> argv = strings_of(j);
		if (!argv.empty()) c.argvs.push_back(std::move(argv));
	} else if (j.is_object()) {
		// named commands (the spec runs them in parallel; one after the other here)
		for (const auto& [name, v] : j.members()) {
			(void)name;
			Command one = command_of(v);
			for (auto& a : one.argvs) c.argvs.push_back(std::move(a));
		}
	}
	return c;
}

// {"source": …, "target": …, "type": …} -> "type=bind,source=…,target=…"
std::string mount_of(const Json& j) {
	if (j.is_string()) return j.as_string();
	if (!j.is_object()) return {};
	std::string out = "type=" + j["type"].as_string_or("bind");
	if (j.has("source")) out += ",source=" + j["source"].as_string();
	if (j.has("target")) out += ",target=" + j["target"].as_string();
	return out;
}

void substitute_command(Command& c, const Vars& vars) {
	for (auto& argv : c.argvs)
		for (std::string& a : argv) a = substitute(a, vars);
}

std::string join_path(std::string_view dir, std::string_view rel) {
	if (rel.empty()) return std::string(dir);
	if (rel.front() == '/' || (rel.size() > 1 && rel[1] == ':')) return std::string(rel); // absolute (POSIX, C:\)
	std::string out(dir);
	if (!out.empty() && out.back() != '/' && out.back() != '\\') out += '/';
	out += rel;
	// "a/b/../c" -> "a/c" (docker is given clean paths)
	std::vector<std::string> parts;
	std::string part;
	const bool absolute = !out.empty() && out.front() == '/';
	auto flush = [&] {
		if (part == "..") {
			if (!parts.empty() && parts.back() != "..") parts.pop_back();
			else parts.push_back(part);
		} else if (!part.empty() && part != ".") {
			parts.push_back(part);
		}
		part.clear();
	};
	for (char c : out) {
		if (c == '/') flush();
		else part += c;
	}
	flush();
	std::string clean = absolute ? "/" : "";
	for (size_t i = 0; i < parts.size(); ++i) clean += (i ? "/" : "") + parts[i];
	return clean;
}

} // namespace

// ---------------------------------------------------------------------------
//  The configuration
// ---------------------------------------------------------------------------

std::string strip_jsonc(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	size_t i = 0;
	if (text.substr(0, 3) == "\xEF\xBB\xBF") i = 3; // BOM
	while (i < text.size()) {
		const char c = text[i];
		if (c == '"') {
			// a string, copied as it is (escapes included)
			out += c;
			++i;
			while (i < text.size()) {
				const char d = text[i];
				out += d;
				++i;
				if (d == '\\' && i < text.size()) {
					out += text[i];
					++i;
				} else if (d == '"') {
					break;
				}
			}
			continue;
		}
		if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
			while (i < text.size() && text[i] != '\n') ++i;
			continue;
		}
		if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
			const size_t end = text.find("*/", i + 2);
			i = end == std::string_view::npos ? text.size() : end + 2;
			out += ' ';
			continue;
		}
		if (c == ',') {
			// a trailing comma: the next meaningful character closes the object / array
			size_t j = i + 1;
			for (;;) {
				while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) ++j;
				if (j + 1 < text.size() && text[j] == '/' && text[j + 1] == '/') {
					while (j < text.size() && text[j] != '\n') ++j;
					continue;
				}
				if (j + 1 < text.size() && text[j] == '/' && text[j + 1] == '*') {
					const size_t end = text.find("*/", j + 2);
					j = end == std::string_view::npos ? text.size() : end + 2;
					continue;
				}
				break;
			}
			if (j < text.size() && (text[j] == '}' || text[j] == ']')) {
				++i;
				continue;
			}
		}
		out += c;
		++i;
	}
	return out;
}

std::optional<Config> parse(std::string_view text, std::string& error) {
	const std::optional<Json> parsed = Json::parse(strip_jsonc(text));
	if (!parsed || !parsed->is_object()) {
		error = "devcontainer.json is not valid JSON (comments and trailing commas are allowed)";
		return std::nullopt;
	}
	const Json& j = *parsed;
	Config c;
	c.name = j["name"].as_string();
	c.image = j["image"].as_string();
	const Json& build = j["build"];
	c.dockerfile = build["dockerfile"].as_string_or(build["dockerFile"].as_string_or(j["dockerFile"].as_string()));
	c.context = build["context"].as_string_or(j["context"].as_string());
	for (const auto& [k, v] : build["args"].members()) c.build_args.emplace_back(k, v.is_string() ? v.as_string() : v.dump());
	c.build_target = build["target"].as_string();
	c.compose_files = strings_of(j["dockerComposeFile"]);
	c.service = j["service"].as_string();
	c.run_services = strings_of(j["runServices"]);
	c.workspace_folder = j["workspaceFolder"].as_string();
	c.workspace_mount = j["workspaceMount"].as_string();
	for (const Json& m : j["mounts"].items())
		if (std::string spec = mount_of(m); !spec.empty()) c.mounts.push_back(std::move(spec));
	c.run_args = strings_of(j["runArgs"]);
	c.container_user = j["containerUser"].as_string();
	c.remote_user = j["remoteUser"].as_string();
	c.container_env = env_of(j["containerEnv"]);
	c.remote_env = env_of(j["remoteEnv"]);
	for (const Json& p : j["forwardPorts"].items()) {
		int port = 0;
		if (p.is_number()) port = p.as_int();
		else if (p.is_string()) { // "db:5432": the port of another service, reached as localhost here
			const std::string& s = p.as_string();
			const size_t colon = s.rfind(':');
			port = std::atoi(s.substr(colon == std::string::npos ? 0 : colon + 1).c_str());
		}
		if (port > 0 && port < 65536 && std::find(c.forward_ports.begin(), c.forward_ports.end(), port) == c.forward_ports.end())
			c.forward_ports.push_back(port);
	}
	c.post_create = command_of(j["postCreateCommand"]);
	c.post_start = command_of(j["postStartCommand"]);
	c.override_command = j["overrideCommand"].as_bool(!c.compose());
	c.shutdown_action = j["shutdownAction"].as_string();
	if (c.compose()) {
		if (c.service.empty()) {
			error = "devcontainer.json names compose files but no \"service\"";
			return std::nullopt;
		}
	} else if (c.image.empty() && c.dockerfile.empty()) {
		error = "devcontainer.json names no \"image\", \"build.dockerfile\" or \"dockerComposeFile\"";
		return std::nullopt;
	}
	return c;
}

std::vector<std::string> config_candidates() { return { ".devcontainer/devcontainer.json", ".devcontainer.json" }; }
std::string subfolder_config(std::string_view name) { return ".devcontainer/" + std::string(name) + "/devcontainer.json"; }

// ---------------------------------------------------------------------------
//  Variables
// ---------------------------------------------------------------------------

std::string basename_of(std::string_view folder) {
	while (folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\')) folder.remove_suffix(1);
	const size_t slash = folder.find_last_of("/\\");
	return std::string(slash == std::string_view::npos ? folder : folder.substr(slash + 1));
}

std::string substitute(std::string_view text, const Vars& vars) {
	std::string out;
	size_t i = 0;
	while (i < text.size()) {
		const size_t start = text.find("${", i);
		if (start == std::string_view::npos) {
			out += text.substr(i);
			break;
		}
		out += text.substr(i, start - i);
		const size_t end = text.find('}', start + 2);
		if (end == std::string_view::npos) {
			out += text.substr(start);
			break;
		}
		const std::string_view name = text.substr(start + 2, end - start - 2);
		if (name == "localWorkspaceFolder") out += vars.local_folder;
		else if (name == "localWorkspaceFolderBasename") out += basename_of(vars.local_folder);
		else if (name == "containerWorkspaceFolder") out += vars.container_folder;
		else if (name == "containerWorkspaceFolderBasename") out += basename_of(vars.container_folder);
		else if (name == "devcontainerId") out += vars.devcontainer_id;
		else if (name.starts_with("localEnv:") || name.starts_with("env:")) {
			std::string_view rest = name.substr(name.find(':') + 1);
			const size_t colon = rest.find(':');
			const std::string var(rest.substr(0, colon));
			const auto it = vars.local_env.find(var);
			if (it != vars.local_env.end() && !it->second.empty()) out += it->second;
			else if (colon != std::string_view::npos) out += rest.substr(colon + 1);
		} else {
			out += text.substr(start, end - start + 1); // ${containerEnv:…} and others: the container resolves them
		}
		i = end + 1;
	}
	return out;
}

void substitute_all(Config& c, Vars& vars) {
	if (c.workspace_folder.empty()) c.workspace_folder = c.compose() ? "/" : default_workspace_folder(vars.local_folder);
	c.workspace_folder = substitute(c.workspace_folder, vars);
	vars.container_folder = c.workspace_folder;
	for (std::string* s : { &c.image, &c.dockerfile, &c.context, &c.build_target, &c.service, &c.workspace_mount, &c.container_user, &c.remote_user })
		*s = substitute(*s, vars);
	for (auto* list : { &c.compose_files, &c.run_services, &c.mounts, &c.run_args })
		for (std::string& s : *list) s = substitute(s, vars);
	for (auto* env : { &c.build_args, &c.container_env, &c.remote_env })
		for (auto& [k, v] : *env) v = substitute(v, vars);
	substitute_command(c.post_create, vars);
	substitute_command(c.post_start, vars);
}

// ---------------------------------------------------------------------------
//  Names
// ---------------------------------------------------------------------------

std::string id_for(std::string_view folder, std::string_view config_file) {
	return std::format("{:012x}", fnv1a(std::string(folder) + "\n" + std::string(config_file)) & 0xFFFFFFFFFFFFull);
}

std::string container_name(std::string_view folder, std::string_view config_file) {
	return "ced-" + docker_word(basename_of(folder)) + "-" + id_for(folder, config_file).substr(0, 6);
}

std::string image_name(std::string_view folder, std::string_view config_file) { return container_name(folder, config_file) + "-image"; }

std::string compose_project(std::string_view folder) {
	std::string p = docker_word(basename_of(folder));
	std::erase(p, '.');
	return p + "_devcontainer";
}

std::string default_workspace_folder(std::string_view folder) { return "/workspaces/" + basename_of(folder); }

// ---------------------------------------------------------------------------
//  Command lines
// ---------------------------------------------------------------------------

std::vector<std::string> Commands::find_existing() const {
	return { docker, "ps", "-a", "--filter", "label=devcontainer.local_folder=" + folder, "--filter", "label=devcontainer.config_file=" + config_file,
		"--format", "{{.ID}}\t{{.Names}}\t{{.State}}" };
}

std::vector<std::string> Commands::build(const Config& c, bool no_cache) const {
	if (c.compose() || c.dockerfile.empty()) return {};
	const std::string context = join_path(config_dir, c.context.empty() ? std::string(".") : c.context);
	std::vector<std::string> argv = { docker, "build", "-f", join_path(config_dir, c.dockerfile), "-t", image_name(folder, config_file) };
	if (no_cache) argv.push_back("--no-cache");
	if (!c.build_target.empty()) argv.insert(argv.end(), { "--target", c.build_target });
	for (const auto& [k, v] : c.build_args) argv.insert(argv.end(), { "--build-arg", k + "=" + v });
	argv.push_back(context);
	return argv;
}

std::vector<std::string> Commands::run(const Config& c) const {
	std::vector<std::string> argv = { docker, "run", "-d", "--name", container_name(folder, config_file), "--label",
		"devcontainer.local_folder=" + folder, "--label", "devcontainer.config_file=" + config_file, "--mount",
		c.workspace_mount.empty() ? "type=bind,source=" + folder + ",target=" + c.workspace_folder : c.workspace_mount };
	for (const std::string& m : c.mounts) argv.insert(argv.end(), { "--mount", m });
	for (const auto& [k, v] : c.container_env) argv.insert(argv.end(), { "-e", k + "=" + v });
	if (!c.container_user.empty()) argv.insert(argv.end(), { "-u", c.container_user });
	for (const std::string& a : c.run_args) argv.push_back(a);
	if (c.override_command) argv.insert(argv.end(), { "--entrypoint", "/bin/sh" });
	argv.push_back(c.dockerfile.empty() ? c.image : image_name(folder, config_file));
	// a container that waits (the image's own command may end at once): stopped cleanly by SIGTERM
	if (c.override_command) argv.insert(argv.end(), { "-c", "echo Container started; trap \"exit 0\" 15; while sleep 1000 & wait $!; do :; done" });
	return argv;
}

namespace {
std::vector<std::string> compose_base(const Commands& k, const Config& c) {
	std::vector<std::string> argv = { k.docker, "compose", "-p", compose_project(k.folder) };
	for (const std::string& f : c.compose_files) argv.insert(argv.end(), { "-f", join_path(k.config_dir, f) });
	return argv;
}
} // namespace

std::vector<std::string> Commands::compose_up(const Config& c, bool build_images) const {
	std::vector<std::string> argv = compose_base(*this, c);
	argv.insert(argv.end(), { "up", "-d" });
	if (build_images) argv.push_back("--build");
	if (!c.run_services.empty()) {
		argv.insert(argv.end(), c.run_services.begin(), c.run_services.end());
		if (std::find(c.run_services.begin(), c.run_services.end(), c.service) == c.run_services.end()) argv.push_back(c.service);
	}
	return argv;
}

std::vector<std::string> Commands::compose_find(const Config& c) const {
	return { docker, "ps", "-a", "--filter", "label=com.docker.compose.project=" + compose_project(folder), "--filter",
		"label=com.docker.compose.service=" + c.service, "--format", "{{.ID}}\t{{.Names}}\t{{.State}}" };
}

std::vector<std::string> Commands::compose_down(const Config& c) const {
	std::vector<std::string> argv = compose_base(*this, c);
	argv.push_back("down");
	return argv;
}

std::vector<std::string> Commands::compose_stop(const Config& c) const {
	std::vector<std::string> argv = compose_base(*this, c);
	argv.push_back("stop");
	return argv;
}

std::vector<std::string> Commands::start(const std::string& container) const { return { docker, "start", container }; }
std::vector<std::string> Commands::stop(const std::string& container) const { return { docker, "stop", container }; }
std::vector<std::string> Commands::remove(const std::string& container) const { return { docker, "rm", "-f", container }; }

std::vector<std::string> Commands::exec(const Config& c, const std::string& container, const std::vector<std::string>& argv) const {
	std::vector<std::string> out = { docker, "exec" };
	if (!c.user().empty()) out.insert(out.end(), { "-u", c.user() });
	if (!c.workspace_folder.empty()) out.insert(out.end(), { "-w", c.workspace_folder });
	for (const auto& [k, v] : c.remote_env) out.insert(out.end(), { "-e", k + "=" + v });
	out.push_back(container);
	out.insert(out.end(), argv.begin(), argv.end());
	return out;
}

std::vector<std::string> Commands::cli_up(bool rebuild) const {
	std::vector<std::string> argv = { "devcontainer", "up", "--workspace-folder", folder, "--config", config_file };
	if (rebuild) argv.push_back("--remove-existing-container");
	return argv;
}

std::optional<Existing> parse_existing(std::string_view output) {
	// the first line that has an id and a name
	size_t start = 0;
	while (start < output.size()) {
		size_t end = output.find('\n', start);
		if (end == std::string_view::npos) end = output.size();
		std::string_view line = trim(output.substr(start, end - start));
		start = end + 1;
		const size_t t1 = line.find('\t');
		if (line.empty() || t1 == std::string_view::npos) continue;
		const size_t t2 = line.find('\t', t1 + 1);
		Existing e;
		e.id = std::string(line.substr(0, t1));
		e.name = std::string(line.substr(t1 + 1, t2 == std::string_view::npos ? std::string_view::npos : t2 - t1 - 1));
		e.state = t2 == std::string_view::npos ? std::string() : std::string(trim(line.substr(t2 + 1)));
		if (!e.id.empty() && !e.name.empty()) return e;
	}
	return std::nullopt;
}

std::optional<CliResult> parse_cli_up(std::string_view output, std::string& error) {
	// the last line that is a JSON object with an "outcome"
	std::optional<Json> answer;
	size_t start = 0;
	while (start < output.size()) {
		size_t end = output.find('\n', start);
		if (end == std::string_view::npos) end = output.size();
		const std::string_view line = trim(output.substr(start, end - start));
		start = end + 1;
		if (line.empty() || line.front() != '{') continue;
		if (auto j = Json::parse(line); j && j->has("outcome")) answer = std::move(j);
	}
	if (!answer) {
		error = "devcontainer up gave no answer";
		return std::nullopt;
	}
	if ((*answer)["outcome"].as_string() != "success") {
		error = (*answer)["message"].as_string_or("devcontainer up failed");
		if (const std::string d = (*answer)["description"].as_string(); !d.empty()) error += ": " + d;
		return std::nullopt;
	}
	CliResult r;
	r.container_id = (*answer)["containerId"].as_string();
	r.remote_user = (*answer)["remoteUser"].as_string();
	r.remote_workspace_folder = (*answer)["remoteWorkspaceFolder"].as_string();
	if (r.container_id.empty()) {
		error = "devcontainer up named no container";
		return std::nullopt;
	}
	return r;
}

std::string shell_quote(std::string_view word) {
	const bool plain = !word.empty() && std::all_of(word.begin(), word.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '/' || c == '=' || c == ':' || c == '@' || c == ',' || c == '+';
	});
	if (plain) return std::string(word);
	std::string out = "'";
	for (char c : word) {
		if (c == '\'') out += "'\\''";
		else out += c;
	}
	return out + "'";
}

std::string shell_join(const std::vector<std::string>& argv) {
	std::string out;
	for (const std::string& a : argv) {
		if (!out.empty()) out += ' ';
		out += shell_quote(a);
	}
	return out;
}

std::vector<std::string> exec_transport(const std::string& docker, const std::string& container, const std::string& user,
	const std::vector<std::string>& env, const std::string& script) {
	std::vector<std::string> argv = { docker, "exec", "-i" };
	if (!user.empty()) argv.insert(argv.end(), { "-u", user });
	for (const std::string& e : env) argv.insert(argv.end(), { "-e", e });
	argv.insert(argv.end(), { container, "sh", "-c", script });
	return argv;
}

// ---------------------------------------------------------------------------
//  The record
// ---------------------------------------------------------------------------

Json Record::to_json() const {
	Json env_json = Json::array(), ports = Json::array();
	for (const std::string& e : env) env_json.push(Json(e));
	for (int p : forward_ports) ports.push(Json(p));
	return Json::object({ { "container", container }, { "host", host }, { "folder", folder }, { "config_file", config_file },
		{ "workspace", workspace }, { "user", user }, { "env", std::move(env_json) }, { "forward_ports", std::move(ports) }, { "compose", compose },
		{ "shutdown_action", shutdown_action } });
}

Record Record::from_json(const Json& j) {
	Record r;
	r.container = j["container"].as_string();
	r.host = j["host"].as_string();
	r.folder = j["folder"].as_string();
	r.config_file = j["config_file"].as_string();
	r.workspace = j["workspace"].as_string();
	r.user = j["user"].as_string();
	for (const Json& e : j["env"].items()) r.env.push_back(e.as_string());
	for (const Json& p : j["forward_ports"].items()) r.forward_ports.push_back(p.as_int());
	r.compose = j["compose"].as_bool();
	r.shutdown_action = j["shutdown_action"].as_string();
	return r;
}

} // namespace ed::remote::devcontainer
