// HTTPS for the account (docs/cloud.md): through curl, as the rest of the editor does (the hub's
// downloads); curl ships with macOS, Windows 10+ and every Linux. The request goes to curl as a
// config on stdin, so tokens never appear on a command line other programs can read. Blocking:
// worker threads only. The account code takes an HttpFn, so tests answer with a fake.
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace ed::account {

struct HttpRequest {
	std::string method = "GET";
	std::string url;
	std::vector<std::pair<std::string, std::string>> headers;
	std::string body;
	int timeout_seconds = 30;
	bool follow_redirects = false; // a profile picture's address may redirect
	long long max_bytes = 0;       // 0: no limit
};

struct HttpResponse {
	int status = 0;      // 0: no answer (network, curl missing)
	std::string body;
	std::string error;   // why there was no answer
	bool ok() const { return status >= 200 && status < 300; }
};

using HttpFn = std::function<HttpResponse(const HttpRequest&)>;

// the request as a curl config (the quoting curl reads); exposed for the tests
std::string curl_config(const HttpRequest& request);
HttpResponse curl_http(const HttpRequest& request);

} // namespace ed::account
