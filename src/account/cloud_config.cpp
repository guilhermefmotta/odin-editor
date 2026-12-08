#include "account/cloud_config.hpp"

#include "account/license.hpp"
#include "core/json.hpp"

#include <cstdlib>
#include <cstring>

namespace ed::account {

namespace {

std::string env(const char* name) {
	const char* v = std::getenv(name);
	return v && *v ? std::string(v) : std::string();
}

std::string trim_slash(std::string s) {
	while (!s.empty() && s.back() == '/') s.pop_back();
	return s;
}

} // namespace

CloudConfig parse_cloud_config(std::string_view text, bool emulator) {
	CloudConfig c;
	const auto parsed = Json::parse(text);
	if (!parsed || !parsed->is_object()) return c;
	const Json& j = *parsed;
	c.project_id = j["projectId"].as_string();
	c.api_key = j["apiKey"].as_string();
	c.functions_url = trim_slash(j["functionsUrl"].as_string());
	if (c.functions_url.empty() && !c.project_id.empty())
		c.functions_url = "https://" + j["functionsRegion"].as_string_or("us-central1") + "-" + c.project_id + ".cloudfunctions.net";
	c.identity_url = "https://identitytoolkit.googleapis.com/v1";
	c.securetoken_url = "https://securetoken.googleapis.com/v1";
	c.public_key = decode_public_key(j["licensePublicKey"].as_string());
	c.google_client_id = j["google"]["clientId"].as_string();
	c.google_client_secret = j["google"]["clientSecret"].as_string();
	c.github_client_id = j["github"]["clientId"].as_string();
	c.upgrade_url = j["upgradeUrl"].as_string();
	if (c.upgrade_url.empty()) c.upgrade_url = kUpgradeUrlPlaceholder;
	if (!emulator) return c;

	const Json& e = j["emulator"];
	c.emulator = true;
	c.project_id = e["projectId"].as_string_or("demo-odin-editor-app");
	c.api_key = e["apiKey"].as_string_or("fake-api-key");
	std::string auth = env("ODIN_CLOUD_AUTH_HOST");
	if (auth.empty()) auth = e["authHost"].as_string_or("127.0.0.1:9099");
	c.identity_url = "http://" + auth + "/identitytoolkit.googleapis.com/v1";
	c.securetoken_url = "http://" + auth + "/securetoken.googleapis.com/v1";
	c.functions_url = trim_slash(env("ODIN_CLOUD_FUNCTIONS_URL"));
	if (c.functions_url.empty()) c.functions_url = trim_slash(e["functionsUrl"].as_string_or("http://127.0.0.1:5001/" + c.project_id + "/us-central1"));
	// the emulator signs with a key made on this computer (npm run keygen in cloud/)
	if (const std::string key = env("ODIN_LICENSE_PUBLIC_KEY"); !key.empty()) c.public_key = decode_public_key(key);
	else if (e.has("licensePublicKey")) c.public_key = decode_public_key(e["licensePublicKey"].as_string());
	return c;
}

const CloudConfig& cloud_config() {
	static const CloudConfig config = [] {
		const char* mode = std::getenv("ODIN_CLOUD");
		return parse_cloud_config(embedded_cloud_json(), mode && std::strcmp(mode, "emulator") == 0);
	}();
	return config;
}

} // namespace ed::account
