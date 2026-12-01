// Port forwarding over the existing connection (docs/remote.md, "Port forwarding"): a local
// listener on 127.0.0.1:<local> per forwarded port; each connection it accepts becomes a
// net/connect stream to 127.0.0.1:<remote> on the target (Host::connect_tcp), bytes pumped both
// ways (the server's credit window for what comes back, acknowledged once written here). No ssh
// process of its own, no UI: RemotePorts (remote/ports_ui) shows and drives it.
#pragma once

#include "remote/host.hpp"
#include "remote/net.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ed::remote {

class PortForwarder {
public:
	struct Forward {
		int remote_port = 0;
		int local_port = 0;
		size_t open = 0;              // connections now
		uint64_t accepted = 0;        // connections since it started
		uint64_t bytes_in = 0, bytes_out = 0; // from the remote / to it
	};

	explicit PortForwarder(std::shared_ptr<Host> host);
	~PortForwarder(); // stops every listener and connection
	PortForwarder(const PortForwarder&) = delete;
	PortForwarder& operator=(const PortForwarder&) = delete;

	// forwards the remote's `remote_port`; `local_port` 0: the same number when it is free here,
	// else any free one. Returns the local port (0, with `error`, when it cannot listen).
	int add(int remote_port, int local_port, std::string& error);
	void remove(int remote_port);
	void clear();
	std::vector<Forward> list() const;
	std::shared_ptr<Host> host() const { return host_; }

private:
	struct Bridge;
	struct Entry {
		Forward info;
		std::unique_ptr<net::Listener> listener;
	};
	void accepted(int remote_port, net::socket_t socket);

	std::shared_ptr<Host> host_;
	mutable std::mutex mutex_;
	std::map<int, Entry> entries_; // by remote port
	std::map<uint64_t, std::shared_ptr<Bridge>> bridges_;
	uint64_t next_bridge_ = 0;
	std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

} // namespace ed::remote
