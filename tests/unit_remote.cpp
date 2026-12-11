// Remote development (docs/remote.md): the frame format, the channel against the server in one
// process, URIs and path mapping, ~/.ssh/config and WSL parsing, recent hosts, the Hosts (local
// and remote) on the same scenario, and the whole connection path for real: a "transport" that
// runs `sh -c` with another HOME stands in for ssh, the slim server binary is installed through
// the bootstrap, then files, watching, search, index, processes, backpressure, cancellation,
// reconnecting and reinstalling are exercised. No network, no real host, nothing outside a
// temporary folder.
#include "core/files.hpp"
#include "core/json.hpp"
#include "remote/channel.hpp"
#include "remote/connection.hpp"
#include "remote/fs_ops.hpp"
#include "remote/host.hpp"
#include "remote/protocol.hpp"
#include "remote/remote_pty.hpp"
#include "remote/server.hpp"
#include "remote/target.hpp"
#include "remote/tree_watcher.hpp"
#include "workspace/workspace_roots.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <future>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace ed;
using namespace ed::remote;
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
bool wait_until(Pred pred, std::chrono::milliseconds limit = 10000ms) {
	const auto end = std::chrono::steady_clock::now() + limit;
	while (std::chrono::steady_clock::now() < end) {
		if (pred()) return true;
		std::this_thread::sleep_for(10ms);
	}
	return pred();
}

// an async Host call, waited for (tests only)
template <class T, class Start>
Result<T> sync(Start start, std::chrono::milliseconds limit = 20000ms) {
	auto promise = std::make_shared<std::promise<Result<T>>>();
	auto future = promise->get_future();
	auto once = std::make_shared<std::atomic<bool>>(false);
	start([promise, once](Result<T> r) {
		if (!once->exchange(true)) promise->set_value(std::move(r));
	});
	if (future.wait_for(limit) != std::future_status::ready) return Result<T>::failure({ "TIMEOUT", "test timed out" });
	return future.get();
}

fs::path temp_root() {
	const fs::path dir = fs::temp_directory_path() / ("ced_remote_tests_" + std::to_string(std::random_device{}()));
	std::error_code error;
	fs::remove_all(dir, error);
	fs::create_directories(dir, error);
	return dir;
}

// ---------------------------------------------------------------------------
//  Framing
// ---------------------------------------------------------------------------

void test_framing() {
	// one frame, a byte at a time
	const std::string one = encode(Json::object({ { "id", 1 }, { "method", "fs/stat" } }), "body");
	FrameDecoder d;
	int frames = 0;
	for (char c : one) {
		d.feed(std::string_view(&c, 1));
		while (auto f = d.next()) {
			++frames;
			CHECK(f->header["method"].as_string() == "fs/stat");
			CHECK(f->body == "body");
		}
	}
	CHECK(frames == 1);
	CHECK(d.buffered() == 0);

	// many frames in one read, then a big body cut at random places
	std::string many;
	for (int i = 0; i < 100; ++i) many += encode(Json::object({ { "id", i } }), std::string(static_cast<size_t>(i), 'x'));
	std::string big(8u << 20, '\0');
	std::mt19937 rng(42);
	for (char& c : big) c = static_cast<char>(rng());
	many += encode(Json::object({ { "stream", 3 } }), big);
	many += encode(Json::object({ { "id", 1000 } }));
	FrameDecoder d2;
	std::vector<Frame> got;
	size_t at = 0;
	while (at < many.size()) {
		const size_t n = std::min<size_t>(many.size() - at, 1 + rng() % 70000);
		d2.feed(std::string_view(many).substr(at, n));
		at += n;
		while (auto f = d2.next()) got.push_back(std::move(*f));
	}
	CHECK(got.size() == 102);
	bool ok = true;
	for (int i = 0; i < 100 && i < static_cast<int>(got.size()); ++i) ok &= got[static_cast<size_t>(i)].header["id"].as_int() == i && got[static_cast<size_t>(i)].body.size() == static_cast<size_t>(i);
	CHECK(ok);
	CHECK(got.size() > 100 && got[100].body == big);
	CHECK(got.size() > 101 && got[101].header["id"].as_int() == 1000 && got[101].body.empty());
	CHECK(!d2.failed());

	// corrupt input: too long, header longer than the frame, not JSON
	FrameDecoder bad;
	std::string b;
	put_u32(b, kMaxFrame + 1);
	put_u32(b, 2);
	bad.feed(b);
	CHECK(!bad.next() && bad.failed());
	FrameDecoder bad2;
	b.clear();
	put_u32(b, 6);
	put_u32(b, 10);
	b += "{}";
	bad2.feed(b);
	CHECK(!bad2.next() && bad2.failed());
	FrameDecoder bad3;
	b.clear();
	put_u32(b, 7);
	put_u32(b, 3);
	b += "[1]";
	bad3.feed(b);
	CHECK(!bad3.next() && bad3.failed());
	CHECK(get_u32("\x01\x02\x03\x04") == 0x01020304u);
}

// ---------------------------------------------------------------------------
//  URIs, targets, path mapping
// ---------------------------------------------------------------------------

void test_targets() {
	auto t = Target::parse("alice@example.com:2222");
	CHECK(t && t->kind == Target::Kind::Ssh && t->user == "alice" && t->host == "example.com" && t->port == 2222);
	CHECK(t && t->key() == "ssh://alice@example.com:2222");
	CHECK(t && t->label() == "SSH: alice@example.com:2222");
	CHECK(t && t->ssh_destination() == "alice@example.com");
	auto alias = Target::parse("acme-dev");
	CHECK(alias && alias->host == "acme-dev" && alias->user.empty() && alias->port == 0 && alias->key() == "ssh://acme-dev");
	auto uri = Target::parse("ssh://bob@build.example.com/srv/acme");
	CHECK(uri && uri->user == "bob" && uri->host == "build.example.com");
	auto wsl = Target::parse("wsl://Ubuntu-24.04");
	CHECK(wsl && wsl->kind == Target::Kind::Wsl && wsl->distro == "Ubuntu-24.04" && wsl->key() == "wsl://Ubuntu-24.04" && wsl->label() == "WSL: Ubuntu-24.04");
	auto v6 = Target::parse("[::1]:22");
	CHECK(v6 && v6->host == "::1" && v6->port == 22 && v6->key() == "ssh://[::1]:22");
	CHECK(Target::parse("local") && Target::parse("local")->local());
	// never an ssh option, a shell word or a port out of range
	CHECK(!Target::parse("-oProxyCommand=touch /tmp/x"));
	CHECK(!Target::parse("alice@-oProxyCommand=x"));
	CHECK(!Target::parse("host;rm -rf ~"));
	CHECK(!Target::parse("host$(id)"));
	CHECK(!Target::parse("example.com:99999"));
	CHECK(!Target::parse("example.com:0"));
	CHECK(!Target::parse(""));
	CHECK(!Target::parse("wsl://bad name"));

	// URIs
	CHECK(is_uri("ssh://acme-dev/srv/acme"));
	CHECK(is_uri("ssh:/acme-dev/srv/acme")); // what lexically_normal() makes of one
	CHECK(is_uri("wsl://Ubuntu/home/alice"));
	CHECK(!is_uri("/home/alice"));
	CHECK(!is_uri("C:/Users/alice"));
	CHECK(!is_uri("sshd/config"));
	auto s = split("ssh://alice@example.com:2222/home/alice/acme/./src/../main.c");
	CHECK(s && s->target.key() == "ssh://alice@example.com:2222" && s->path == "/home/alice/acme/main.c");
	auto s2 = split("ssh:/acme-dev");
	CHECK(s2 && s2->target.host == "acme-dev" && s2->path == "/");
	auto s3 = split("wsl:\\\\Ubuntu\\home\\alice"); // Windows separators
	CHECK(s3 && s3->target.distro == "Ubuntu" && s3->path == "/home/alice");
	CHECK(!split("/home/alice"));
	CHECK(join(*Target::parse("acme-dev"), "/srv/acme/") == "ssh://acme-dev/srv/acme");
	CHECK(join(*Target::parse("acme-dev"), "/") == "ssh://acme-dev/");
	CHECK(canonical("ssh:/acme-dev/srv//acme") == "ssh://acme-dev/srv/acme");
	CHECK(canonical("/usr/local") == "/usr/local");
	CHECK(key_of("ssh://acme-dev/x") == "ssh://acme-dev");
	CHECK(key_of("/x").empty());
	CHECK(normalize_posix("a/b/../c//d/.") == "/a/c/d");
	CHECK(normalize_posix("/..") == "/");
	CHECK(parent_posix("/srv/acme") == "/srv" && parent_posix("/srv") == "/" && parent_posix("/") == "/");
	CHECK(join_posix("/srv", "acme") == "/srv/acme" && join_posix("/srv/", "/etc") == "/etc" && join_posix("/srv/acme", "..") == "/srv");
	CHECK(is_remote_path(fs::path("ssh://acme-dev/srv")));
	CHECK(!is_remote_path(fs::path("/srv")));
	// a URI survives fs::path and lexically_normal (the editor's paths are fs::path)
	const fs::path normal = fs::path("ssh://acme-dev/srv/acme").lexically_normal();
	CHECK(split_path(normal) && split_path(normal)->path == "/srv/acme" && canonical(files::generic(normal)) == "ssh://acme-dev/srv/acme");
	CHECK(split_path(fs::path("ssh://acme-dev/srv/acme") / "src/main.c")->path == "/srv/acme/src/main.c");

	// the workspace's roots and shown paths with a remote root
	WorkspaceRoots roots({ fs::path("ssh://alice@example.com/home/alice/acme") });
	CHECK(roots.size() == 1 && roots.list()[0].name == "acme");
	CHECK(files::generic(roots.primary()) == "ssh://alice@example.com/home/alice/acme");
	CHECK(roots.relative(fs::path("ssh://alice@example.com/home/alice/acme/src/main.c")) == "src/main.c");
	CHECK(files::generic(roots.absolute("src/main.c")) == "ssh://alice@example.com/home/alice/acme/src/main.c");
	CHECK(roots.root_of(fs::path("ssh://alice@example.com/home/alice/acme/src/main.c")) == 0);
	CHECK(roots.root_of(fs::path("ssh://alice@example.com/home/alice/other")) == -1);

	// platforms
	CHECK(platform_id("Linux", "x86_64") == "linux-x86_64");
	CHECK(platform_id("Linux", "aarch64") == "linux-arm64");
	CHECK(platform_id("Darwin", "arm64\n") == "darwin-arm64");
	CHECK(platform_id("Linux", "amd64") == "linux-x86_64");
	CHECK(platform_id("SunOS", "sparc").empty());
	CHECK(!local_platform_id().empty());

	// transport command lines
	const std::vector<std::string> words = split_command("env HOME=\"/tmp/a b\" sh -c");
	CHECK(words.size() == 4 && words[1] == "HOME=/tmp/a b" && words[3] == "-c");
	const std::string script = Connection::bootstrap_script("v0.4.0-1-gabc;rm", false);
	CHECK(script.find('\'') == std::string::npos);
	CHECK(script.find("v0.4.0-1-gabc_rm") != std::string::npos);
	CHECK(script.find("--remote-server") != std::string::npos);
	ConnectOptions o;
	auto ssh = Connection::create(*Target::parse("alice@example.com:2222"), o);
	const std::vector<std::string> argv = ssh->transport_argv(false);
	// "ssh", or Windows's own C:/Windows/System32/OpenSSH/ssh.exe
	CHECK(fs::path(argv.front()).stem() == "ssh" && std::find(argv.begin(), argv.end(), "BatchMode=yes") != argv.end());
	CHECK(std::find(argv.begin(), argv.end(), "2222") != argv.end());
	CHECK(argv.size() >= 3 && argv[argv.size() - 3] == "--" && argv[argv.size() - 2] == "alice@example.com");
	CHECK(argv.back().rfind("sh -c '", 0) == 0 && argv.back().back() == '\'');
	auto wsl_conn = Connection::create(*Target::parse("wsl://Ubuntu"), o);
	const std::vector<std::string> wargv = wsl_conn->transport_argv(false);
	CHECK(wargv.size() == 7 && wargv[0] == "wsl.exe" && wargv[2] == "Ubuntu" && wargv[3] == "-e" && wargv[5] == "-c");
}

void test_ssh_config_and_wsl(const fs::path& dir) {
	const fs::path ssh = dir / "ssh";
	fs::create_directories(ssh / "config.d");
	files::write(ssh / "config.d" / "work", "Host build-box\n  HostName build.example.com\n");
	const std::string config =
		"# hosts\n"
		"Host acme-dev acme-db\n"
		"  HostName dev.example.com\n"
		"  User alice\n"
		"Host *.example.com !secret\n"
		"Host=\"quoted-host\"\n"
		"host lower-case\n"
		"Include config.d/*\n"
		"Host acme-dev\n";
	const std::vector<std::string> hosts = ssh_config_hosts(config, ssh);
	CHECK((hosts == std::vector<std::string>{ "acme-dev", "acme-db", "quoted-host", "lower-case", "build-box" }));
	CHECK(ssh_config_hosts("Host -oProxyCommand=x\n").empty());

	// wsl.exe -l -q: UTF-16LE with a BOM and CR LF
	std::string raw;
	auto utf16 = [&](std::string_view text) {
		for (char c : text) {
			raw += c;
			raw += '\0';
		}
	};
	raw += "\xFF\xFE";
	utf16("Ubuntu-24.04\r\ndocker-desktop\r\nDebian\r\n\r\n");
	const std::vector<std::string> distros = parse_wsl_list(raw);
	CHECK((distros == std::vector<std::string>{ "Ubuntu-24.04", "Debian" }));
	CHECK((parse_wsl_list("Alpine\nUbuntu\n") == std::vector<std::string>{ "Alpine", "Ubuntu" }));
}

void test_recent_hosts(const fs::path& dir) {
	RecentHosts r;
	r.touch(*Target::parse("acme-dev"), "/srv/acme", 100);
	r.touch(*Target::parse("alice@example.com"), "", 200);
	r.touch(*Target::parse("acme-dev"), "/srv/other/", 300);
	r.touch(Target{}, "/tmp", 400); // Local is never a recent host
	CHECK(r.list().size() == 2);
	CHECK(r.list()[0].target == "ssh://acme-dev" && r.list()[0].last == 300);
	CHECK((r.list()[0].folders == std::vector<std::string>{ "/srv/other", "/srv/acme" }));
	const fs::path file = dir / "config" / "remote-hosts.json";
	CHECK(r.save(file));
	RecentHosts back;
	CHECK(back.load(file));
	CHECK(back.list().size() == 2 && back.list()[1].target == "ssh://alice@example.com");
	CHECK(back.find("ssh://acme-dev") && back.find("ssh://acme-dev")->folders.size() == 2);
	back.forget("ssh://acme-dev");
	CHECK(back.list().size() == 1);
	for (int i = 0; i < 30; ++i) back.touch(*Target::parse("host" + std::to_string(i)), "/x" + std::to_string(i % 15), i);
	CHECK(back.list().size() == RecentHosts::kMaxHosts);
	// junk in the file: skipped, not trusted
	const RecentHosts junk = RecentHosts::from_json(*Json::parse(R"({"hosts":[{"target":"-oProxyCommand=x"},{"target":"ok-host","folders":["a/../b"]}]})"));
	CHECK(junk.list().size() == 1 && junk.list()[0].folders[0] == "/b");
}

// ---------------------------------------------------------------------------
//  fs_ops and the tree watcher
// ---------------------------------------------------------------------------

void test_fs_ops(const fs::path& dir) {
	const std::string root = files::generic(dir / "fs");
	Error e;
	CHECK(fsops::mkdir(root + "/a/b", true, e));
	CHECK(!fsops::mkdir(root + "/a", false, e) && e.code == "EEXIST");
	FileStat st;
	CHECK(fsops::write_all(root + "/a/one.txt", "hello", std::nullopt, st, e) && st.size == 5 && st.type == FileStat::Type::File);
	// conditional write: the stamp it was read with
	FileStat stale = st;
	CHECK(fsops::write_all(root + "/a/one.txt", "hello world", stale, st, e));
	CHECK(!fsops::write_all(root + "/a/one.txt", "mine", stale, st, e) && e.code == "CONFLICT");
	std::string data;
	bool eof = false;
	CHECK(fsops::read(root + "/a/one.txt", 6, 0, data, st, eof, e) && data == "world" && eof);
	// chunks: out of order is refused, in order lands atomically
	CHECK(fsops::write_chunk(root + "/a/two.txt", "t1", 0, "abc", false, std::nullopt, false, st, e));
	CHECK(!fs::exists(root + "/a/two.txt"));
	CHECK(!fsops::write_chunk(root + "/a/two.txt", "t1", 10, "zzz", false, std::nullopt, false, st, e) && e.code == "BADREQ");
	CHECK(fsops::write_chunk(root + "/a/two.txt", "t2", 0, "abc", false, std::nullopt, false, st, e));
	CHECK(fsops::write_chunk(root + "/a/two.txt", "t2", 3, "def", true, std::nullopt, false, st, e) && st.size == 6);
	CHECK(files::read(fs::path(root + "/a/two.txt"), data) && data == "abcdef");
	// no temporary left behind
	std::vector<DirEntry> entries;
	CHECK(fsops::list(root + "/a", entries, e));
	CHECK(entries.size() == 3 && entries[0].name == "b" && entries[0].is_dir && entries[1].name == "one.txt" && entries[2].name == "two.txt");
#ifndef _WIN32
	// permissions survive a save
	fs::permissions(root + "/a/one.txt", fs::perms::owner_all);
	CHECK(fsops::write_all(root + "/a/one.txt", "#!/bin/sh\n", std::nullopt, st, e));
	CHECK((fs::status(root + "/a/one.txt").permissions() & fs::perms::owner_exec) != fs::perms::none);
	// a link is written through
	fs::create_symlink(root + "/a/two.txt", root + "/a/link.txt");
	CHECK(fsops::write_all(root + "/a/link.txt", "through", std::nullopt, st, e));
	CHECK(fs::is_symlink(root + "/a/link.txt") && files::read(fs::path(root + "/a/two.txt"), data) && data == "through");
#endif
	CHECK(fsops::rename(root + "/a/two.txt", root + "/a/three.txt", false, e));
	CHECK(!fsops::rename(root + "/a/one.txt", root + "/a/three.txt", false, e) && e.code == "EEXIST");
	CHECK(fsops::stat(root + "/a/three.txt").exists && !fsops::stat(root + "/a/two.txt").exists);
	CHECK(!fsops::read(root + "/nope", 0, 0, data, st, eof, e) && e.code == "ENOENT");
	CHECK(!fsops::list(root + "/a/three.txt", entries, e) && e.code == "ENOTDIR");
	CHECK(fsops::remove(root + "/a", true, e) && !fs::exists(root + "/a"));
	CHECK(fsops::expand("~") == files::generic(files::home()));
}

void test_tree_watcher(const fs::path& dir) {
	const std::string root = files::generic(dir / "watched");
	fs::create_directories(root + "/src");
	fs::create_directories(root + "/node_modules/pkg");
	std::mutex m;
	std::vector<Change> seen;
	TreeWatcher w;
	const bool started = w.start(root, true, [](std::string_view n) { return n == "node_modules"; }, [&](std::vector<Change>&& c) {
		std::lock_guard lock(m);
		seen.insert(seen.end(), c.begin(), c.end());
	});
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
	CHECK(started);
#endif
	if (!started) return;
	std::this_thread::sleep_for(200ms); // FSEvents starts listening asynchronously
	files::write(fs::path(root + "/src/new.c"), "int x;");
	files::write(fs::path(root + "/node_modules/pkg/ignored.js"), "x");
	fs::create_directories(root + "/src/deep/er");
	files::write(fs::path(root + "/src/deep/er/inner.c"), "y");
	auto has = [&](const std::string& path, std::optional<Change::Type> type = std::nullopt) {
		std::lock_guard lock(m);
		return std::any_of(seen.begin(), seen.end(), [&](const Change& c) { return c.path == path && (!type || c.type == *type); });
	};
	CHECK(wait_until([&] { return has(root + "/src/new.c") && has(root + "/src/deep/er/inner.c"); }));
	fs::remove(root + "/src/new.c");
	CHECK(wait_until([&] { return has(root + "/src/new.c", Change::Type::Deleted); }));
	std::this_thread::sleep_for(300ms);
	CHECK(!has(root + "/node_modules/pkg/ignored.js"));
	w.stop();
}

// ---------------------------------------------------------------------------
//  The channel against the server, in one process
// ---------------------------------------------------------------------------

// bytes from the client to the server: a blocking queue the server's read() takes from
class Pipe {
public:
	void write(std::string_view bytes) {
		{
			std::lock_guard lock(m_);
			data_.append(bytes);
		}
		cv_.notify_all();
	}
	long read(char* out, size_t size) {
		std::unique_lock lock(m_);
		cv_.wait(lock, [&] { return closed_ || !data_.empty(); });
		if (data_.empty()) return 0;
		const size_t n = std::min(size, data_.size());
		std::copy_n(data_.data(), n, out);
		data_.erase(0, n);
		return static_cast<long>(n);
	}
	void close() {
		{
			std::lock_guard lock(m_);
			closed_ = true;
		}
		cv_.notify_all();
	}

private:
	std::mutex m_;
	std::condition_variable cv_;
	std::string data_;
	bool closed_ = false;
};

void test_channel_server(const fs::path& dir) {
	Pipe to_server;
	auto channel = std::make_shared<Channel>([&](std::string frame) {
		to_server.write(frame);
		return true;
	});
	std::string preamble;
	bool marker = false;
	std::mutex feed_mutex;
	std::thread server([&] {
		serve([&](char* b, size_t n) { return to_server.read(b, n); }, [&](std::string_view bytes) {
			std::lock_guard lock(feed_mutex);
			if (!marker) { // the marker line first, then frames
				preamble.append(bytes);
				const size_t nl = preamble.find('\n');
				if (nl == std::string::npos) return true;
				marker = true;
				const std::string rest = preamble.substr(nl + 1);
				if (!rest.empty()) channel->feed(rest);
				return true;
			}
			channel->feed(bytes);
			return true;
		});
	});
	Reply init = channel->call("initialize", Json::object({ { "protocol", kProtocolVersion } }));
	CHECK(init.ok() && init.result["protocol"].as_int() == kProtocolVersion && init.result["version"].as_string() == version());
	CHECK(preamble.rfind(kServerMarker, 0) == 0);

	const std::string root = files::generic(dir / "chan");
	CHECK(channel->call("fs/mkdir", Json::object({ { "path", root }, { "parents", true } })).ok());
	// a body bigger than a chunk is refused by nobody: the server writes what it gets
	std::string big(3u << 20, 'q');
	Reply w = channel->call("fs/write", Json::object({ { "path", root + "/big.bin" }, { "token", "x" }, { "offset", 0 }, { "final", true } }), big);
	CHECK(w.ok() && w.result["size"].as_number() == static_cast<double>(big.size()));
	Reply r = channel->call("fs/read", Json::object({ { "path", root + "/big.bin" }, { "offset", 0 } }));
	CHECK(r.ok() && r.body.size() == kFileChunk && !r.result["eof"].as_bool());
	Reply missing = channel->call("fs/stat", Json::object({ { "path", root + "/nope" } }));
	CHECK(missing.ok() && !missing.result["exists"].as_bool());
	Reply bad = channel->call("fs/list", Json::object({ { "path", root + "/nope" } }));
	CHECK(!bad.ok() && bad.error->code == "ENOENT");
	Reply unknown = channel->call("no/such", Json::object());
	CHECK(!unknown.ok() && unknown.error->code == "UNSUPPORTED");

	// many requests at once, answered out of order, each to its own caller
	std::atomic<int> answered{ 0 }, right{ 0 };
	for (int i = 0; i < 200; ++i) {
		const std::string name = root + "/f" + std::to_string(i);
		channel->request("fs/write", Json::object({ { "path", name }, { "token", "t" }, { "offset", 0 }, { "final", true } }), std::to_string(i),
			[&, i](Reply reply) {
				if (reply.ok() && reply.result["size"].as_int() == static_cast<int>(std::to_string(i).size())) ++right;
				++answered;
			});
	}
	CHECK(wait_until([&] { return answered == 200; }));
	CHECK(right == 200);

	// cancellation: a search over many files, cancelled at once
	for (int i = 0; i < 20; ++i) fs::create_directories(root + "/tree/d" + std::to_string(i));
	for (int i = 0; i < 400; ++i) files::write(fs::path(root + "/tree/d" + std::to_string(i % 20) + "/f" + std::to_string(i) + ".txt"), std::string(20000, 'a') + "needle\n");
	std::atomic<bool> done{ false };
	std::optional<Error> error;
	std::atomic<int> batches{ 0 };
	const uint64_t id = channel->request("search/text", Json::object({ { "root", root + "/tree" }, { "query", "needle" } }), {},
		[&](Reply reply) {
			error = reply.error;
			done = true;
		},
		[&](const Json&, std::string_view) { ++batches; });
	channel->cancel(id);
	CHECK(done && error && error->code == "CANCELLED");
	// a full search afterwards still works (the channel is fine)
	std::atomic<int> hits{ 0 };
	Reply full = channel->call("search/text", Json::object({ { "root", root + "/tree" }, { "query", "NEEDLE" } }));
	if (!full.ok()) std::fprintf(stderr, "search: %s\n", full.error->message.c_str());
	else if (full.result["hits"].as_int() != 400) std::fprintf(stderr, "search: %s\n", full.result.dump().c_str());
	CHECK(full.ok() && full.result["hits"].as_int() == 400 && full.result["files"].as_int() == 400);
	(void)hits;

	// a close fails what is pending, at once
	std::atomic<bool> failed{ false };
	to_server.close();
	server.join();
	channel->close({ "DISCONNECTED", "gone" });
	channel->request("fs/stat", Json::object({ { "path", "/" } }), {}, [&](Reply reply) { failed = !reply.ok() && reply.error->code == "DISCONNECTED"; });
	CHECK(failed);
}

// ---------------------------------------------------------------------------
//  A Host, local or remote: the same scenario
// ---------------------------------------------------------------------------

void exercise_host(const std::shared_ptr<Host>& host, const std::string& root, const char* who) {
	std::fprintf(stderr, "  host scenario: %s\n", who);
	CHECK(sync<bool>([&](auto done) { host->mkdir(root + "/proj/src", true, done); }).ok());
	// a watch first: what follows is pushed to it
	std::mutex m;
	std::vector<Change> changes;
	const uint64_t watch = host->watch(root + "/proj", true, [&](std::vector<Change>&& c) {
		std::lock_guard lock(m);
		changes.insert(changes.end(), c.begin(), c.end());
	});
	CHECK(watch != 0);
	std::this_thread::sleep_for(300ms);

	// write / read / stat, a file bigger than a chunk (several ranges)
	std::string big(2'500'000, '\0');
	for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>('a' + i % 26);
	auto w = sync<FileStat>([&](auto done) { host->write(root + "/proj/src/big.txt", big, std::nullopt, done); });
	CHECK(w.ok() && w.value.size == big.size());
	auto r = sync<FileData>([&](auto done) { host->read(root + "/proj/src/big.txt", done); });
	CHECK(r.ok() && r.value.data == big && r.value.stat.same_content_stamp(w.value));
	// conflict: changed behind the editor's back
	std::this_thread::sleep_for(20ms);
	CHECK(sync<FileStat>([&](auto done) { host->write(root + "/proj/src/big.txt", "other", std::nullopt, done); }).ok());
	auto conflict = sync<FileStat>([&](auto done) { host->write(root + "/proj/src/big.txt", "mine", w.value, done); });
	CHECK(!conflict.ok() && conflict.error->code == "CONFLICT");
	CHECK(sync<FileStat>([&](auto done) { host->write(root + "/proj/src/main.c", "int main() { return needle; }\n", std::nullopt, done); }).ok());
	auto st = sync<FileStat>([&](auto done) { host->stat(root + "/proj/src/main.c", done); });
	CHECK(st.ok() && st.value.exists && st.value.size == 30);
	auto ls = sync<std::vector<DirEntry>>([&](auto done) { host->list(root + "/proj/src", done); });
	CHECK(ls.ok() && ls.value.size() == 2 && ls.value[0].name == "big.txt");
	CHECK(sync<bool>([&](auto done) { host->rename(root + "/proj/src/main.c", root + "/proj/src/app.c", false, done); }).ok());
	auto gone = sync<FileData>([&](auto done) { host->read(root + "/proj/src/main.c", done); });
	CHECK(!gone.ok() && gone.error->code == "ENOENT");

	// pushed changes (no polling)
	auto saw = [&](const std::string& path, Change::Type type) {
		std::lock_guard lock(m);
		return std::any_of(changes.begin(), changes.end(), [&](const Change& c) { return c.path == path && c.type == type; });
	};
	CHECK(wait_until([&] { return saw(root + "/proj/src/app.c", Change::Type::Created); }));
	CHECK(wait_until([&] { return saw(root + "/proj/src/main.c", Change::Type::Deleted); }));

	// the index and search in files
	std::vector<IndexEntry> entries;
	std::mutex em;
	auto count = sync<size_t>([&](auto done) {
		host->index({ { root + "/proj", "", 0, "", 0 } }, 1000, [&](std::vector<IndexEntry>&& b) {
			std::lock_guard lock(em);
			entries.insert(entries.end(), b.begin(), b.end());
		}, done);
	});
	CHECK(count.ok() && count.value == 3 && entries.size() == 3);
	CHECK(std::any_of(entries.begin(), entries.end(), [](const IndexEntry& e) { return e.path == "src/app.c" && !e.is_dir && e.depth == 1; }));
	std::vector<text_search::FileHits> found;
	SearchQuery q;
	q.root = root + "/proj";
	q.query = "needle";
	q.overrides["src/big.txt"] = "unsaved needle here\nand a needle\n";
	auto summary = sync<SearchSummary>([&](auto done) {
		host->search(q, [&](std::vector<text_search::FileHits>&& b) {
			std::lock_guard lock(em);
			found.insert(found.end(), b.begin(), b.end());
		}, done);
	});
	CHECK(summary.ok() && summary.value.hits == 3 && summary.value.files == 2);
	CHECK(std::any_of(found.begin(), found.end(), [](const auto& f) { return f.path == "src/app.c" && f.hits.size() == 1 && f.hits[0].column == 20; }));
	SearchQuery bad = q;
	bad.query = "(";
	bad.options.regex = true;
	auto bad_result = sync<SearchSummary>([&](auto done) { host->search(bad, [](auto&&) {}, done); });
	CHECK(!bad_result.ok() && bad_result.error->code == "BADREQ");

	// processes: run to completion, then a pty
#ifndef _WIN32
	auto ex = sync<ExecResult>([&](auto done) { host->exec({ "sh", "-c", "cat; echo \"$GREETING\" >&2; exit 3" }, root + "/proj", { "GREETING=hi" }, "piped", done); });
	CHECK(ex.ok() && ex.value.code == 3 && ex.value.out == "piped" && ex.value.err == "hi\n");
	SpawnSpec spec;
	spec.argv = { "sh" };
	spec.cwd = root + "/proj/src";
	spec.rows = 30;
	spec.cols = 100;
	std::unique_ptr<Pty> pty = spawn_pty(host, spec);
	CHECK(pty != nullptr);
	if (pty) {
		pty->write("pwd; stty size; echo $TERM; exit\n");
		std::string out;
		char buffer[4096];
		const auto end = std::chrono::steady_clock::now() + 10s;
		for (;;) {
			const Pty::ReadResult rr = pty->read(buffer, sizeof(buffer), 200);
			out.append(buffer, rr.bytes);
			if (rr.eof || std::chrono::steady_clock::now() > end) break;
		}
		CHECK(out.find("/proj/src") != std::string::npos);
		CHECK(out.find("30 100") != std::string::npos);
		CHECK(out.find("xterm-256color") != std::string::npos);
	}
#endif
	host->unwatch(watch);
	CHECK(sync<bool>([&](auto done) { host->remove(root + "/proj", true, done); }).ok());
}

// ---------------------------------------------------------------------------
//  The whole path: transport, bootstrap, install, handshake, reconnect
// ---------------------------------------------------------------------------

#ifndef _WIN32
ConnectOptions local_transport(const fs::path& remote_home, const std::string& binary, std::atomic<int>* installs = nullptr) {
	ConnectOptions o;
	o.transport = { "env", "HOME=" + files::generic(remote_home), "sh", "-c" };
	o.find_binary = [binary, installs](const std::string& platform, std::vector<std::string>& looked) {
		looked.push_back(binary);
		if (installs) ++*installs;
		return platform == local_platform_id() ? fs::path(binary) : fs::path();
	};
	o.first_backoff = 200ms;
	o.connect_timeout = 20000ms;
	return o;
}

void test_connection(const fs::path& dir) {
	const std::string binary = REMOTE_SERVER_BINARY;
	const fs::path remote_home = dir / "remote-home";
	fs::create_directories(remote_home);
	std::atomic<int> installs{ 0 };
	auto connection = Connection::create(*Target::parse("acme-dev"), local_transport(remote_home, binary, &installs));
	std::mutex m;
	std::vector<Connection::State> states;
	connection->add_listener([&](Connection::State s, const std::string&) {
		std::lock_guard lock(m);
		states.push_back(s);
	});
	connection->connect();
	CHECK(wait_until([&] { return connection->connected() || connection->state() == Connection::State::Error; }, 30000ms));
	if (!connection->connected()) {
		std::fprintf(stderr, "connection failed: %s\n", connection->detail().c_str());
		CHECK(false);
		return;
	}
	CHECK(installs == 1); // installed on first use
	CHECK(fs::exists(remote_home / ".odin-server" / version() / "odin-server"));
	{
		std::lock_guard lock(m);
		CHECK(std::find(states.begin(), states.end(), Connection::State::Installing) != states.end());
	}
	const ServerInfo info = connection->info();
	CHECK(info.home == files::generic(remote_home));
	CHECK(info.version == version() && info.protocol == kProtocolVersion);

	auto host = make_remote_host(connection);
	register_host(host);
	CHECK(host_by_key("ssh://acme-dev") == host);
	const Located located = host_for(fs::path("ssh://acme-dev/srv/acme/main.c"));
	CHECK(located.host == host && located.path == "/srv/acme/main.c");
	CHECK(host_for(fs::path("/usr/include")).host == local_host());
	CHECK(host->home() == files::generic(remote_home));

	exercise_host(host, files::generic(dir / "remote-files"), "remote");

	// a second connection: already installed, no upload
	auto again = Connection::create(*Target::parse("acme-dev"), local_transport(remote_home, binary, &installs));
	again->connect();
	CHECK(wait_until([&] { return again->connected(); }, 20000ms));
	CHECK(installs == 1);
	again->disconnect();
	CHECK(again->state() == Connection::State::Disconnected);
	auto refused = sync<FileStat>([&](auto done) { make_remote_host(again)->stat("/", done); });
	CHECK(!refused.ok() && refused.error->code == "DISCONNECTED");

	// interleaved streams: two processes writing at once and a read in the middle, flow control on
	const std::string root = files::generic(dir / "streams");
	fs::create_directories(root);
	struct Sink {
		std::mutex m;
		std::string data;
		std::atomic<bool> exited{ false };
		int code = 0;
	};
	auto run = [&](const std::string& cmd, std::shared_ptr<Sink> sink) {
		SpawnSpec s;
		s.argv = { "sh", "-c", cmd };
		s.cwd = root;
		SpawnCallbacks cb;
		cb.on_output = [sink](std::string_view d) {
			std::lock_guard lock(sink->m);
			sink->data.append(d);
		};
		cb.on_exit = [sink](int code) {
			sink->code = code;
			sink->exited = true;
		};
		return host->spawn(s, cb);
	};
	auto a = std::make_shared<Sink>(), b = std::make_shared<Sink>();
	auto pa = run("i=0; while [ $i -lt 3000 ]; do echo A$i; i=$((i+1)); done", a);
	auto pb = run("i=0; while [ $i -lt 3000 ]; do echo B$i; i=$((i+1)); done; exit 7", b);
	auto mid = sync<FileStat>([&](auto done) { host->stat(root, done); });
	CHECK(mid.ok() && mid.value.is_dir());
	CHECK(wait_until([&] { return a->exited && b->exited; }, 20000ms));
	CHECK(b->code == 7);
	auto lines_ok = [](const std::string& data, char tag) {
		size_t expect = 0, at = 0;
		while (at < data.size()) {
			const size_t nl = data.find('\n', at);
			if (nl == std::string::npos || data.substr(at, nl - at) != std::string(1, tag) + std::to_string(expect)) return false;
			++expect;
			at = nl + 1;
		}
		return expect == 3000;
	};
	CHECK(lines_ok(a->data, 'A'));
	CHECK(lines_ok(b->data, 'B'));

	// backpressure: 4 MB of output, nothing acknowledged: at most the window arrives; then acks let the rest come
	auto flood = std::make_shared<Sink>();
	auto pf = run("head -c 4000000 /dev/zero", flood);
	// a slow runner may take a while to start it: wait for the first bytes, then give the window time to fill
	CHECK(wait_until([&] {
		std::lock_guard lock(flood->m);
		return !flood->data.empty();
	}, 10000ms));
	std::this_thread::sleep_for(800ms);
	size_t before;
	{
		std::lock_guard lock(flood->m);
		before = flood->data.size();
	}
	CHECK(before > 0 && before <= kStreamWindow);
	CHECK(!flood->exited);
	size_t acked = 0;
	CHECK(wait_until([&] {
		size_t have;
		{
			std::lock_guard lock(flood->m);
			have = flood->data.size();
		}
		if (have > acked) {
			pf->consumed(have - acked);
			acked = have;
		}
		return have == 4000000 && flood->exited;
	}, 20000ms));

	// a killed process ends
	auto sleeper = std::make_shared<Sink>();
	auto ps = run("sleep 30", sleeper);
	std::this_thread::sleep_for(200ms);
	ps->kill();
	CHECK(wait_until([&] { return sleeper->exited.load(); }, 10000ms));

	// reconnecting: the transport dies, requests in flight fail, watches come back
	std::mutex cm;
	std::vector<Change> changes;
	fs::create_directories(root + "/w");
	const uint64_t watch = host->watch(root + "/w", true, [&](std::vector<Change>&& c) {
		std::lock_guard lock(cm);
		changes.insert(changes.end(), c.begin(), c.end());
	});
	std::this_thread::sleep_for(300ms);
	auto long_one = std::make_shared<Sink>();
	auto pl = run("sleep 30", long_one);
	std::this_thread::sleep_for(200ms);
	const int generation = connection->generation();
	connection->drop_transport_for_test();
	CHECK(wait_until([&] { return connection->state() != Connection::State::Connected; }, 5000ms));
	CHECK(wait_until([&] { return long_one->exited.load(); }, 5000ms)); // its process went with the connection
	CHECK(wait_until([&] { return connection->connected(); }, 20000ms));
	CHECK(connection->generation() == generation + 1);
	{
		std::lock_guard lock(m);
		CHECK(std::find(states.begin(), states.end(), Connection::State::Reconnecting) != states.end());
	}
	std::this_thread::sleep_for(500ms); // the watch is subscribed again
	files::write(fs::path(root + "/w/after.txt"), "x");
	CHECK(wait_until([&] {
		std::lock_guard lock(cm);
		return std::any_of(changes.begin(), changes.end(), [&](const Change& c) { return c.path == root + "/w/after.txt"; });
	}));
	host->unwatch(watch);

	// server version mismatch with the same protocol (phase 4): it works, flagged stale (the editor
	// offers "Update Server"); no silent reinstall (a persistent server's terminals would end)
	std::atomic<int> reinstalls{ 0 };
	ConnectOptions old = local_transport(remote_home, binary, &reinstalls);
	old.version = "v0.0.1-old";
	auto mismatch = Connection::create(*Target::parse("acme-dev"), old);
	mismatch->connect();
	CHECK(wait_until([&] { return mismatch->connected() || mismatch->state() == Connection::State::Error; }, 30000ms));
	CHECK(mismatch->connected() && mismatch->info().stale);
	CHECK(reinstalls == 1); // installed once (its folder was empty), not reinstalled
	mismatch->disconnect();

	// no binary for the platform: an error that says where it looked and how to build one
	ConnectOptions none = local_transport(dir / "empty-home", binary);
	fs::create_directories(dir / "empty-home");
	none.find_binary = [](const std::string&, std::vector<std::string>& looked) {
		looked.push_back("/opt/acme/dist/remote/linux-x86_64/odin-server");
		return fs::path();
	};
	auto missing = Connection::create(*Target::parse("acme-dev"), none);
	missing->connect();
	CHECK(wait_until([&] { return missing->state() == Connection::State::Error; }, 20000ms));
	CHECK(missing->detail().find("No server binary") != std::string::npos);
	CHECK(missing->detail().find("/opt/acme/dist/remote/linux-x86_64/odin-server") != std::string::npos);
	CHECK(missing->detail().find("package_remote_server.sh") != std::string::npos);

	// a transport that cannot start, a host that never answers
	ConnectOptions broken = local_transport(remote_home, binary);
	broken.transport = { "/nonexistent/ssh" };
	auto nossh = Connection::create(*Target::parse("acme-dev"), broken);
	nossh->connect();
	CHECK(wait_until([&] { return nossh->state() == Connection::State::Error; }, 10000ms));
	ConnectOptions silent = local_transport(remote_home, binary);
	silent.transport = { "sh", "-c", "exec sleep 30", "--" }; // one process, as ssh is (dash keeps a child)
	silent.connect_timeout = 500ms;
	auto mute = Connection::create(*Target::parse("acme-dev"), silent);
	mute->connect();
	CHECK(wait_until([&] { return mute->state() == Connection::State::Error; }, 10000ms));
	CHECK(mute->detail().find("did not answer") != std::string::npos);

	unregister_host("ssh://acme-dev");
	CHECK(host_by_key("ssh://acme-dev") == nullptr);
	CHECK(!host_for(fs::path("ssh://acme-dev/x")).host);
	connection->disconnect();
}
#endif

} // namespace

int main() {
	const fs::path dir = temp_root();
	test_framing();
	test_targets();
	test_ssh_config_and_wsl(dir);
	test_recent_hosts(dir);
	test_fs_ops(dir);
	test_tree_watcher(dir);
	test_channel_server(dir);
	exercise_host(local_host(), files::generic(dir / "local-files"), "local");
#ifndef _WIN32
	test_connection(dir);
#endif
	std::error_code error;
	fs::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
