#include "daemon/daemon_client.hpp"

#include "core/files.hpp"
#include "core/ipc.hpp"
#include "daemon/daemon_model.hpp"

namespace ed::daemon {

std::string service_endpoint() {
	std::string text;
	if (!files::read(info_file(), text)) return {};
	const auto j = Json::parse(text);
	return j && j->is_object() ? (*j)["endpoint"].as_string() : std::string();
}

std::optional<Json> service_call(const std::string& method, Json params, std::string& error) {
	const std::string endpoint = service_endpoint();
	if (endpoint.empty()) {
		error = "the background service does not run";
		return std::nullopt;
	}
	ipc::Client client(endpoint);
	return client.call(method, std::move(params), error);
}

bool service_running() {
	std::string error;
	return service_call("ping", Json::object(), error).has_value();
}

std::optional<Json> editor_call(const std::string& method, Json params, std::string& error) {
	// current.json only: the environment of a service started from a Claude session may name
	// another editor's endpoint
	std::string text;
	if (!files::read(ipc::current_file(), text)) {
		error = "no editor runs";
		return std::nullopt;
	}
	const auto j = Json::parse(text);
	const std::string endpoint = j && j->is_object() ? (*j)["endpoint"].as_string() : std::string();
	if (endpoint.empty()) {
		error = "no editor runs";
		return std::nullopt;
	}
	ipc::Client client(endpoint);
	return client.call(method, std::move(params), error);
}

} // namespace ed::daemon
