// Dev Containers (docs/remote.md, "Dev Containers"): devcontainer.json as JSONC (comments, trailing
// commas), image / Dockerfile / compose configurations, the variables, the docker command lines
// the editor runs (exactly), the `devcontainer up` answer, container targets (ctr:// URIs, keys,
// labels, the docker host), the transport (`docker exec -i … sh -c '<bootstrap>'`, through ssh when
// the docker is a host's), and the whole path with a fake docker (tests/fakes/fake_docker.py): the
// container created, found again, started, its postCreateCommand run, the editor's server
// installed in it through the exec's stdin and spoken to. No real docker, no network.
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"
#include "remote/connection.hpp"
#include "remote/devcontainer.hpp"
#include "remote/host.hpp"
#include "remote/protocol.hpp"
#include "remote/target.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::remote;
namespace dc = ed::remote::devcontainer;
using namespace std::chrono_literals;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

template <class Pred>
bool wait_until(Pred pred, std::chrono::milliseconds limit = 15000ms) {
	const auto end = std::chrono::steady_clock::now() + limit;
	while (std::chrono::steady_clock::now() < end) {
		if (pred()) return true;
		std::this_thread::sleep_for(20ms);
	}
	return pred();
}

bool has(const std::vector<std::string>& argv, const std::string& word) { return std::find(argv.begin(), argv.end(), word) != argv.end(); }

std::string joined(const std::vector<std::string>& argv) {
	std::string out;
	for (const std::string& a : argv) out += (out.empty() ? "" : " ") + a;
	return out;
}

void test_jsonc() {
	CHECK(dc::strip_jsonc("{\"a\": 1, // one\n \"b\": [1, 2,],\n}") == "{\"a\": 1, \n \"b\": [1, 2]\n}");
	// comment markers and commas inside strings are text
	const std::string s = dc::strip_jsonc("{\"url\": \"http://x/*y*/\", \"t\": \"a,]\" /* c */ }");
	CHECK(s.find("http://x/*y*/") != std::string::npos && s.find("a,]") != std::string::npos && s.find("/* c */") == std::string::npos);
	// an escaped quote does not end the string
	CHECK(dc::strip_jsonc("{\"q\": \"say \\\"hi\\\" // not a comment\"}") == "{\"q\": \"say \\\"hi\\\" // not a comment\"}");
	// a trailing comma with a comment after it
	const auto j = Json::parse(dc::strip_jsonc("[1, 2, /* end */ ]"));
	CHECK(j && j->size() == 2);
	CHECK(dc::strip_jsonc("\xEF\xBB\xBF{}") == "{}");
}

void test_parse() {
	std::string error;
	// an image, with the common keys
	const char* image = R"({
		// the dev image
		"name": "Acme",
		"image": "mcr.microsoft.com/devcontainers/base:ubuntu",
		"workspaceFolder": "/workspaces/${localWorkspaceFolderBasename}",
		"mounts": ["source=acme-cache,target=/cache,type=volume", {"source": "/var/run/docker.sock", "target": "/var/run/docker.sock", "type": "bind"}],
		"containerEnv": {"APP_ENV": "dev", "HOME_COPY": "${localEnv:HOME}"},
		"remoteEnv": {"PATH": "${containerEnv:PATH}:/opt/tools", "TOKEN": "${localEnv:ACME_TOKEN:none}"},
		"remoteUser": "alice",
		"forwardPorts": [8080, "db:5432", 8080],
		"postCreateCommand": "npm ci",
		"postStartCommand": ["make", "serve"],
		"runArgs": ["--cap-add=SYS_PTRACE"],
		"features": {"ghcr.io/devcontainers/features/go:1": {}},
	})";
	auto c = dc::parse(image, error);
	CHECK(c.has_value());
	if (!c) return;
	CHECK(c->name == "Acme" && c->image.find("ubuntu") != std::string::npos && !c->compose());
	CHECK(c->mounts.size() == 2 && c->mounts[1] == "type=bind,source=/var/run/docker.sock,target=/var/run/docker.sock");
	CHECK(c->forward_ports.size() == 2 && c->forward_ports[0] == 8080 && c->forward_ports[1] == 5432);
	CHECK(c->post_create.argvs.size() == 1 && c->post_create.argvs[0] == std::vector<std::string>({ "sh", "-c", "npm ci" }));
	CHECK(c->post_start.argvs.size() == 1 && c->post_start.argvs[0] == std::vector<std::string>({ "make", "serve" }));
	CHECK(c->user() == "alice" && c->override_command);

	dc::Vars vars;
	vars.local_folder = "/home/alice/src/acme";
	vars.local_env = { { "HOME", "/home/alice" } };
	dc::substitute_all(*c, vars);
	CHECK(c->workspace_folder == "/workspaces/acme" && vars.container_folder == "/workspaces/acme");
	CHECK(c->container_env[1].second == "/home/alice");
	CHECK(c->remote_env[0].second == "${containerEnv:PATH}:/opt/tools"); // the container resolves it
	CHECK(c->remote_env[1].second == "none");                             // ${localEnv:…:default}

	// a Dockerfile
	auto d = dc::parse(R"({"build": {"dockerfile": "Dockerfile", "context": "..", "args": {"GO": "1.23"}, "target": "dev"}})", error);
	CHECK(d && d->dockerfile == "Dockerfile" && d->context == ".." && d->build_args.size() == 1 && d->build_target == "dev");
	auto legacy = dc::parse(R"({"dockerFile": "Dockerfile.dev"})", error);
	CHECK(legacy && legacy->dockerfile == "Dockerfile.dev");

	// docker compose
	auto k = dc::parse(R"({"dockerComposeFile": ["../docker-compose.yml", "compose.dev.yml"], "service": "app",
		"runServices": ["app", "db"], "workspaceFolder": "/workspace", "shutdownAction": "stopCompose", "postCreateCommand": {"deps": "go mod download", "tools": ["make", "tools"]}})",
		error);
	CHECK(k && k->compose() && k->service == "app" && k->compose_files.size() == 2 && k->run_services.size() == 2);
	CHECK(k && !k->override_command && k->shutdown_action == "stopCompose");
	CHECK(k && k->post_create.argvs.size() == 2);

	// errors
	CHECK(!dc::parse("{ not json", error) && error.find("not valid JSON") != std::string::npos);
	CHECK(!dc::parse(R"({"name": "nothing"})", error) && error.find("image") != std::string::npos);
	CHECK(!dc::parse(R"({"dockerComposeFile": "a.yml"})", error) && error.find("service") != std::string::npos);
	CHECK(dc::config_candidates().front() == ".devcontainer/devcontainer.json");
	CHECK(dc::subfolder_config("go") == ".devcontainer/go/devcontainer.json");
}

void test_commands() {
	std::string error;
	dc::Commands k;
	k.folder = "/home/alice/src/acme";
	k.config_file = "/home/alice/src/acme/.devcontainer/devcontainer.json";
	k.config_dir = "/home/alice/src/acme/.devcontainer";
	const std::string name = dc::container_name(k.folder, k.config_file);
	CHECK(name.rfind("ced-acme-", 0) == 0 && name.size() == 15);
	CHECK(name == dc::container_name(k.folder, k.config_file)); // stable
	CHECK(name != dc::container_name("/home/alice/src/other/acme", k.config_file));
	CHECK(dc::compose_project("/x/My.App") == "myapp_devcontainer");
	CHECK(dc::basename_of("C:\\src\\acme\\") == "acme" && dc::basename_of("/srv/acme") == "acme");

	auto c = dc::parse(R"({"build": {"dockerfile": "Dockerfile", "context": "..", "args": {"GO": "1.23"}}, "remoteUser": "alice",
		"containerEnv": {"APP_ENV": "dev"}, "mounts": ["source=cache,target=/cache,type=volume"], "runArgs": ["--init"]})", error);
	dc::Vars vars;
	vars.local_folder = k.folder;
	dc::substitute_all(*c, vars);
	const auto build = k.build(*c, false);
	CHECK(joined(build) == "docker build -f /home/alice/src/acme/.devcontainer/Dockerfile -t " + name + "-image --build-arg GO=1.23 /home/alice/src/acme");
	CHECK(has(k.build(*c, true), "--no-cache"));
	const auto run = k.run(*c);
	CHECK(joined(run).rfind("docker run -d --name " + name + " --label devcontainer.local_folder=/home/alice/src/acme --label devcontainer.config_file=", 0) == 0);
	CHECK(has(run, "type=bind,source=/home/alice/src/acme,target=/workspaces/acme"));
	CHECK(has(run, "source=cache,target=/cache,type=volume") && has(run, "APP_ENV=dev") && has(run, "--init"));
	CHECK(has(run, "--entrypoint") && has(run, name + "-image") && run.back().find("while sleep 1000") != std::string::npos);
	CHECK(joined(k.find_existing()) ==
		"docker ps -a --filter label=devcontainer.local_folder=/home/alice/src/acme --filter label=devcontainer.config_file=" + k.config_file +
			" --format {{.ID}}\t{{.Names}}\t{{.State}}");
	CHECK(joined(k.exec(*c, name, { "sh", "-c", "npm ci" })) == "docker exec -u alice -w /workspaces/acme " + name + " sh -c npm ci");
	CHECK(joined(k.start(name)) == "docker start " + name && joined(k.stop(name)) == "docker stop " + name && joined(k.remove(name)) == "docker rm -f " + name);

	auto compose = dc::parse(R"({"dockerComposeFile": "../compose.yml", "service": "app", "runServices": ["db"]})", error);
	dc::substitute_all(*compose, vars);
	CHECK(compose->workspace_folder == "/");
	CHECK(joined(k.compose_up(*compose, true)) == "docker compose -p acme_devcontainer -f /home/alice/src/acme/compose.yml up -d --build db app");
	CHECK(joined(k.compose_find(*compose)) ==
		"docker ps -a --filter label=com.docker.compose.project=acme_devcontainer --filter label=com.docker.compose.service=app --format {{.ID}}\t{{.Names}}\t{{.State}}");
	CHECK(joined(k.compose_down(*compose)) == "docker compose -p acme_devcontainer -f /home/alice/src/acme/compose.yml down");
	CHECK(joined(k.cli_up(true)) == "devcontainer up --workspace-folder /home/alice/src/acme --config " + k.config_file + " --remove-existing-container");

	const auto e = dc::parse_existing("\n0a1b2c3d4e5f\tced-acme-1a2b3c\texited\n");
	CHECK(e && e->id == "0a1b2c3d4e5f" && e->name == "ced-acme-1a2b3c" && !e->running());
	CHECK(!dc::parse_existing("") && !dc::parse_existing("junk"));
	const auto cli = dc::parse_cli_up("[1 ms] Start: Run\n{\"outcome\":\"success\",\"containerId\":\"f00d\",\"remoteUser\":\"node\",\"remoteWorkspaceFolder\":\"/workspaces/acme\"}\n", error);
	CHECK(cli && cli->container_id == "f00d" && cli->remote_user == "node" && cli->remote_workspace_folder == "/workspaces/acme");
	CHECK(!dc::parse_cli_up("{\"outcome\":\"error\",\"message\":\"Command failed\",\"description\":\"no docker\"}", error) && error == "Command failed: no docker");

	CHECK(dc::shell_quote("plain-word_1.2/x") == "plain-word_1.2/x" && dc::shell_quote("it's") == "'it'\\''s'" && dc::shell_quote("") == "''");

	dc::Record r;
	r.container = name;
	r.folder = k.folder;
	r.user = "alice";
	r.env = { "TOKEN=x" };
	r.forward_ports = { 8080 };
	const dc::Record back = dc::Record::from_json(*Json::parse(r.to_json().dump()));
	CHECK(back.container == name && back.user == "alice" && back.env.size() == 1 && back.forward_ports == std::vector<int>{ 8080 });
}

void test_targets() {
	const auto t = Target::parse("ctr://acme-app");
	CHECK(t && t->kind == Target::Kind::Container && t->container == "acme-app" && t->host.empty());
	CHECK(t && t->key() == "ctr://acme-app" && t->label() == "Container: acme-app" && t->badge() == "Container" && t->docker_host().local());
	const auto on = Target::parse("ctr://acme-app@alice@example.com:2222");
	CHECK(on && on->container == "acme-app" && on->host == "example.com" && on->user == "alice" && on->port == 2222);
	CHECK(on && on->key() == "ctr://acme-app@alice@example.com:2222" && on->label() == "Container: acme-app on example.com");
	CHECK(on && on->docker_host().key() == "ssh://alice@example.com:2222");
	CHECK(!Target::parse("ctr://-bad") && !Target::parse("ctr://a@-oProxyCommand=x"));
	const auto s = split("ctr://acme-app@acme-dev/workspaces/acme/src/main.go");
	CHECK(s && s->target.container == "acme-app" && s->target.host == "acme-dev" && s->path == "/workspaces/acme/src/main.go");
	CHECK(is_uri("ctr://acme-app/x") && is_uri("ctr:/acme-app/x") && files::is_remote(fs::path("ctr://acme-app/x")));
	CHECK(is_remote_cwd(fs::path("ctr://acme-app/workspaces")));
	CHECK(files::remote_base("ctr:/acme-app/w/a") == "ctr://acme-app");
	CHECK(join(*t, "/workspaces/acme") == "ctr://acme-app/workspaces/acme");

	// the transport: docker exec on this computer, the same through ssh for a host's docker
	ConnectOptions o;
	o.docker = "docker";
	o.container_user = "alice";
	o.container_env = { "TOKEN=a b" };
	o.keep_minutes = 30;
	auto local = Connection::create(*t, o);
	const std::vector<std::string> argv = local->transport_argv(false);
	CHECK(argv.size() == 11 && argv[0] == "docker" && argv[1] == "exec" && argv[2] == "-i" && argv[3] == "-u" && argv[4] == "alice");
	CHECK(argv.size() == 11 && argv[5] == "-e" && argv[6] == "TOKEN=a b" && argv[7] == "acme-app" && argv[8] == "sh" && argv[9] == "-c");
	CHECK(argv.back().find("--remote-server --persist=30") != std::string::npos && argv.back().find('\'') == std::string::npos);
	auto remote = Connection::create(*on, o);
	const std::vector<std::string> rargv = remote->transport_argv(false);
	CHECK(rargv.front().find("ssh") != std::string::npos && has(rargv, "2222") && has(rargv, "alice@example.com"));
	CHECK(rargv.back().rfind("docker exec -i -u alice -e 'TOKEN=a b' acme-app sh -c '", 0) == 0 && rargv.back().back() == '\'');
	// Settings › Remote: the ssh program, its extra options (never a stray host or command), the server folder
	ConnectOptions s2;
	s2.ssh = "/opt/bin/ssh";
	s2.ssh_args = { "-o", "StrictHostKeyChecking=accept-new", "evil-host", "-4" };
	s2.server_dir = "~/tools/ced";
	auto ssh = Connection::create(*Target::parse("acme-dev"), s2);
	const std::vector<std::string> sargv = ssh->transport_argv(false);
	CHECK(sargv.front() == "/opt/bin/ssh" && has(sargv, "StrictHostKeyChecking=accept-new") && has(sargv, "-4") && !has(sargv, "evil-host"));
	CHECK(sargv.back().find("d=\"$HOME/tools/ced/") != std::string::npos);
	CHECK(Connection::server_dir_expr("") == "$HOME/.custom-editor-server");
	CHECK(Connection::server_dir_expr("/opt/ced/") == "/opt/ced");
	CHECK(Connection::server_dir_expr("x\"; rm -rf /") == "$HOME/.custom-editor-server");
	CHECK(Connection::server_dir_expr("$PATH/x") == "$HOME/.custom-editor-server");
	CHECK(Connection::server_dir_expr("tools") == "$HOME/tools");
}

#ifndef _WIN32
// the whole path with the fake docker: create, find, start, postCreateCommand, the server in it
void test_fake_docker(const fs::path& dir) {
	const fs::path root = dir / "docker";
	const fs::path bin = dir / "bin";
	const fs::path folder = dir / "src" / "acme";
	fs::create_directories(root);
	fs::create_directories(bin);
	fs::create_directories(folder / ".devcontainer");
	const fs::path docker = bin / "docker";
	fs::copy_file(fs::path(FAKES_DIR) / "fake_docker.py", docker, fs::copy_options::overwrite_existing);
	fs::permissions(docker, fs::perms::owner_all, fs::perm_options::add);
	::setenv("FAKE_DOCKER_ROOT", files::generic(root).c_str(), 1);
	::setenv("HOME", files::generic(dir).c_str(), 1); // the fake's log goes there
	files::write(folder / ".devcontainer" / "devcontainer.json", R"({
		"image": "acme/dev:latest", // what the container runs
		"workspaceFolder": "${localWorkspaceFolder}",
		"remoteUser": "alice",
		"remoteEnv": {"ACME_MODE": "container"},
		"forwardPorts": [8080],
		"postCreateCommand": "echo created-by-post-create > post-create.txt",
	})");
	std::string text, error;
	CHECK(files::read(folder / ".devcontainer" / "devcontainer.json", text));
	auto c = dc::parse(text, error);
	CHECK(c.has_value());
	if (!c) return;
	dc::Vars vars;
	vars.local_folder = files::generic(folder);
	dc::substitute_all(*c, vars);
	dc::Commands k;
	k.docker = files::generic(docker);
	k.folder = files::generic(folder);
	k.config_file = files::generic(folder / ".devcontainer" / "devcontainer.json");
	k.config_dir = files::generic(folder / ".devcontainer");
	auto run = [&](const std::vector<std::string>& argv) {
		const ProcessResult r = Process::run(argv, dir);
		if (!r.started || r.exit_code != 0) std::fprintf(stderr, "%s: %d %s %s\n", joined(argv).c_str(), r.exit_code, r.out.c_str(), r.err.c_str());
		return r;
	};
	CHECK(!dc::parse_existing(run(k.find_existing()).out)); // none yet
	CHECK(run(k.run(*c)).exit_code == 0);
	const auto e = dc::parse_existing(run(k.find_existing()).out);
	CHECK(e && e->running() && e->name == dc::container_name(k.folder, k.config_file));
	if (!e) return;
	for (const auto& argv : c->post_create.argvs) CHECK(run(k.exec(*c, e->name, argv)).exit_code == 0);
	CHECK(fs::exists(folder / "post-create.txt")); // ran in the workspace folder
	// stopped, found stopped, started again
	CHECK(run(k.stop(e->name)).exit_code == 0);
	const auto stopped = dc::parse_existing(run(k.find_existing()).out);
	CHECK(stopped && !stopped->running());
	CHECK(run(k.start(e->name)).exit_code == 0);

	// the editor's server in the container: installed through the exec's stdin, then spoken to
	ConnectOptions o;
	o.docker = files::generic(docker);
	o.container_user = c->user();
	for (const auto& [name, value] : c->remote_env) o.container_env.push_back(name + "=" + value);
	const std::string binary = REMOTE_SERVER_BINARY;
	o.find_binary = [binary](const std::string& platform, std::vector<std::string>& looked) {
		looked.push_back(binary);
		return platform == local_platform_id() ? fs::path(binary) : fs::path();
	};
	o.connect_timeout = 20000ms;
	Target t;
	t.kind = Target::Kind::Container;
	t.container = e->name;
	auto connection = Connection::create(t, o);
	connection->connect();
	CHECK(wait_until([&] { return connection->connected() || connection->state() == Connection::State::Error; }, 30000ms));
	if (!connection->connected()) {
		std::fprintf(stderr, "container connection: %s\n", connection->detail().c_str());
		CHECK(false);
		return;
	}
	const fs::path installed = root / e->name / "home" / ".custom-editor-server" / version() / "custom_editor";
	CHECK(fs::exists(installed));
	CHECK(connection->info().home == files::generic(root / e->name / "home"));
	auto host = make_remote_host(connection);
	std::atomic<bool> done{ false };
	ExecResult er;
	host->exec({ "sh", "-c", "echo $ACME_MODE $USER; cat post-create.txt" }, files::generic(folder), {}, {}, [&](Result<ExecResult> r) {
		if (r.ok()) er = r.value;
		done = true;
	});
	CHECK(wait_until([&] { return done.load(); }));
	CHECK(er.code == 0 && er.out == "container alice\ncreated-by-post-create\n");
	// what docker was asked: the exec transport with the user and the environment
	std::string log;
	files::read(dir / ".fake-docker.log", log);
	CHECK(log.find("exec -i -u alice -e ACME_MODE=container " + e->name + " sh -c d=") != std::string::npos);
	connection->disconnect();

	// a removed container: a clear error that says what to do
	CHECK(run(k.remove(e->name)).exit_code == 0);
	auto gone = Connection::create(t, o);
	gone->connect();
	CHECK(wait_until([&] { return gone->state() == Connection::State::Error; }, 20000ms));
	CHECK(gone->detail().find("Reopen in Container") != std::string::npos);
	gone->disconnect();

	// a compose configuration: up creates the service's container, found by its labels
	files::write(folder / "compose.yml", "services:\n  app:\n    image: acme/app\n  db:\n    image: postgres:16\n");
	auto compose = dc::parse(R"({"dockerComposeFile": "../compose.yml", "service": "app", "workspaceFolder": "/workspace"})", error);
	dc::substitute_all(*compose, vars);
	CHECK(run(k.compose_up(*compose, false)).exit_code == 0);
	const auto svc = dc::parse_existing(run(k.compose_find(*compose)).out);
	CHECK(svc && svc->name == "acme_devcontainer-app-1" && svc->running());
	CHECK(run(k.compose_down(*compose)).exit_code == 0);
	CHECK(!dc::parse_existing(run(k.compose_find(*compose)).out));
}
#endif

} // namespace

int main() {
	std::error_code error;
	fs::path dir = fs::temp_directory_path() / ("ced_remote_ctr_" + std::to_string(std::random_device{}()));
	fs::create_directories(dir, error);
	dir = fs::canonical(dir, error);
	test_jsonc();
	test_parse();
	test_commands();
	test_targets();
#ifndef _WIN32
	test_fake_docker(dir);
#endif
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
