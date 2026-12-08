#include "account/http.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <cstdlib>
#include <format>

namespace ed::account {

namespace {

std::string curl_quote(std::string_view text) {
	std::string out = "\"";
	for (char c : text) {
		switch (c) {
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default: out += c;
		}
	}
	return out + "\"";
}

constexpr std::string_view kMarker = "\n--odin-http-status:";

} // namespace

std::string curl_config(const HttpRequest& request) {
	std::string c;
	c += "url = " + curl_quote(request.url) + "\n";
	c += "request = " + curl_quote(request.method) + "\n";
	for (const auto& [name, value] : request.headers) c += "header = " + curl_quote(name + ": " + value) + "\n";
	// data-raw: a body starting with '@' is not a file name
	if (!request.body.empty() || request.method == "POST") c += "data-raw = " + curl_quote(request.body) + "\n";
	c += std::format("max-time = {}\n", request.timeout_seconds);
	c += "connect-timeout = 10\n";
	if (request.follow_redirects) c += "location\nmax-redirs = 5\n";
	if (request.max_bytes > 0) c += std::format("max-filesize = {}\n", request.max_bytes);
	c += "proto = \"=https,http\"\n";
	c += "silent\nshow-error\n";
	c += "write-out = " + curl_quote(std::string(kMarker) + "%{http_code}") + "\n";
	return c;
}

HttpResponse curl_http(const HttpRequest& request) {
	HttpResponse out;
#ifdef _WIN32
	// Windows 10+ has curl.exe in System32; PATH may not say so in every environment
	std::string curl = Process::which("curl");
	if (curl.empty()) {
		const char* root = std::getenv("SystemRoot");
		curl = std::string(root ? root : "C:\\Windows") + "\\System32\\curl.exe";
	}
#else
	const std::string curl = "curl";
#endif
	const ProcessResult r = Process::run({ curl, "--config", "-" }, files::home(), curl_config(request));
	if (!r.started) {
		out.error = "curl could not be started (is it installed?)";
		return out;
	}
	const size_t mark = r.out.rfind(kMarker);
	if (mark == std::string::npos) {
		out.error = r.err.empty() ? std::format("curl exited with {}", r.exit_code) : r.err;
		return out;
	}
	out.status = std::atoi(r.out.c_str() + mark + kMarker.size());
	out.body = r.out.substr(0, mark);
	if (out.status == 0) {
		out.error = r.err.empty() ? std::format("no answer (curl exited with {})", r.exit_code) : r.err;
		while (!out.error.empty() && (out.error.back() == '\n' || out.error.back() == '\r')) out.error.pop_back();
	}
	return out;
}

} // namespace ed::account
