#include "remote/port_forward.hpp"

#include <condition_variable>
#include <deque>
#include <thread>

namespace ed::remote {

// One accepted connection: its local socket and the remote stream, pumped both ways.
//   local -> remote: a reader thread (recv, write to the stream; the local half close becomes
//                    net/close)
//   remote -> local: the stream's output queued and written by a writer thread, acknowledged
//                    once written (the transport's reader never waits on a slow local client)
struct PortForwarder::Bridge {
	uint64_t id = 0;
	int remote_port = 0;
	net::socket_t socket = net::invalid_socket();
	std::shared_ptr<ProcessHandle> remote;
	std::thread reader, writer;
	std::mutex mutex;
	std::condition_variable cv;
	std::deque<std::string> to_local;
	bool remote_done = false, quit = false;

	void push(std::string_view data) {
		{
			std::lock_guard lock(mutex);
			to_local.emplace_back(data);
		}
		cv.notify_all();
	}
	void remote_closed() {
		{
			std::lock_guard lock(mutex);
			remote_done = true;
		}
		cv.notify_all();
	}
	void stop() {
		{
			std::lock_guard lock(mutex);
			quit = true;
		}
		cv.notify_all();
		net::shutdown_both(socket);
		if (remote) remote->kill();
	}
	~Bridge() {
		stop();
		for (std::thread* t : { &reader, &writer }) {
			if (!t->joinable()) continue;
			if (t->get_id() == std::this_thread::get_id()) t->detach();
			else t->join();
		}
		remote.reset();
		net::close_socket(socket);
	}
};

PortForwarder::PortForwarder(std::shared_ptr<Host> host) : host_(std::move(host)) { net::init(); }

PortForwarder::~PortForwarder() {
	*alive_ = false;
	clear();
}

int PortForwarder::add(int remote_port, int local_port, std::string& error) {
	if (remote_port <= 0 || remote_port > 65535) {
		error = "not a port";
		return 0;
	}
	{
		std::lock_guard lock(mutex_);
		if (const auto it = entries_.find(remote_port); it != entries_.end()) return it->second.info.local_port;
	}
	auto listener = std::make_unique<net::Listener>();
	std::weak_ptr<std::atomic<bool>> alive = alive_;
	auto on_accept = [this, alive, remote_port](net::socket_t s) {
		const auto a = alive.lock();
		if (!a || !*a) {
			net::close_socket(s);
			return;
		}
		accepted(remote_port, s);
	};
	// the same number as on the remote when it is free here (a URL printed there works as is)
	bool ok = false;
	if (local_port > 0) ok = listener->start(local_port, on_accept, error);
	else {
		std::string ignored;
		ok = listener->start(remote_port, on_accept, ignored) || listener->start(0, on_accept, error);
	}
	if (!ok) return 0;
	const int port = listener->port();
	std::lock_guard lock(mutex_);
	Entry& e = entries_[remote_port];
	e.info.remote_port = remote_port;
	e.info.local_port = port;
	e.listener = std::move(listener);
	return port;
}

void PortForwarder::accepted(int remote_port, net::socket_t s) {
	auto bridge = std::make_shared<Bridge>();
	bridge->remote_port = remote_port;
	bridge->socket = s;
	{
		std::lock_guard lock(mutex_);
		const auto it = entries_.find(remote_port);
		if (it == entries_.end()) {
			net::close_socket(s);
			return;
		}
		++it->second.info.accepted;
		++it->second.info.open;
		bridge->id = ++next_bridge_;
		bridges_[bridge->id] = bridge;
	}
	std::weak_ptr<Bridge> weak = bridge;
	std::weak_ptr<std::atomic<bool>> alive = alive_;
	SpawnCallbacks cb;
	cb.on_output = [weak, this, alive, remote_port](std::string_view data) {
		if (auto b = weak.lock()) b->push(data);
		if (auto a = alive.lock(); a && *a) {
			std::lock_guard lock(mutex_);
			if (auto it = entries_.find(remote_port); it != entries_.end()) it->second.info.bytes_in += data.size();
		}
	};
	cb.on_exit = [weak](int) {
		if (auto b = weak.lock()) b->remote_closed();
	};
	cb.on_error = [weak](const Error&) {
		if (auto b = weak.lock()) b->remote_closed();
	};
	bridge->remote = host_->connect_tcp("127.0.0.1", remote_port, std::move(cb));
	if (!bridge->remote) bridge->remote_closed();
	// when both directions are over, the bridge goes (from another thread than its own)
	const uint64_t id = bridge->id;
	auto finish = [this, alive, id, remote_port] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		std::shared_ptr<Bridge> gone;
		{
			std::lock_guard lock(mutex_);
			const auto it = bridges_.find(id);
			if (it == bridges_.end()) return;
			gone = std::move(it->second);
			bridges_.erase(it);
			if (auto e = entries_.find(remote_port); e != entries_.end() && e->second.info.open > 0) --e->second.info.open;
		}
		std::thread([gone = std::move(gone)]() mutable { gone.reset(); }).detach();
	};
	Bridge* raw = bridge.get();
	auto reader_done = std::make_shared<std::atomic<int>>(0);
	auto one_side_done = [reader_done, finish] {
		if (reader_done->fetch_add(1) == 1) finish();
	};
	raw->reader = std::thread([raw, this, alive, remote_port, one_side_done] {
		std::string buffer(64 * 1024, '\0');
		for (;;) {
			const long n = net::recv_some(raw->socket, buffer.data(), buffer.size());
			if (n <= 0) break;
			if (!raw->remote || !raw->remote->write(std::string_view(buffer.data(), static_cast<size_t>(n)))) break;
			if (auto a = alive.lock(); a && *a) {
				std::lock_guard lock(mutex_);
				if (auto it = entries_.find(remote_port); it != entries_.end()) it->second.info.bytes_out += static_cast<uint64_t>(n);
			}
		}
		if (raw->remote) raw->remote->close_input(); // the local client is done sending
		one_side_done();
	});
	raw->writer = std::thread([raw, one_side_done] {
		for (;;) {
			std::string data;
			{
				std::unique_lock lock(raw->mutex);
				raw->cv.wait(lock, [raw] { return raw->quit || raw->remote_done || !raw->to_local.empty(); });
				if (raw->to_local.empty()) break; // the remote closed (or a stop) and all was written
				data = std::move(raw->to_local.front());
				raw->to_local.pop_front();
			}
			if (!net::send_all(raw->socket, data)) {
				net::shutdown_both(raw->socket);
				if (raw->remote) raw->remote->kill();
				break;
			}
			if (raw->remote) raw->remote->consumed(data.size());
		}
		// the remote side ended: the local client sees the end too (its reader then ends)
		net::shutdown_both(raw->socket);
		one_side_done();
	});
}

void PortForwarder::remove(int remote_port) {
	std::unique_ptr<net::Listener> listener;
	std::vector<std::shared_ptr<Bridge>> bridges;
	{
		std::lock_guard lock(mutex_);
		const auto it = entries_.find(remote_port);
		if (it == entries_.end()) return;
		listener = std::move(it->second.listener);
		entries_.erase(it);
		for (auto b = bridges_.begin(); b != bridges_.end();) {
			if (b->second->remote_port == remote_port) {
				bridges.push_back(std::move(b->second));
				b = bridges_.erase(b);
			} else {
				++b;
			}
		}
	}
	if (listener) listener->stop();
	bridges.clear(); // joins their threads
}

void PortForwarder::clear() {
	std::vector<int> ports;
	{
		std::lock_guard lock(mutex_);
		for (const auto& [port, e] : entries_) ports.push_back(port);
	}
	for (int port : ports) remove(port);
}

std::vector<PortForwarder::Forward> PortForwarder::list() const {
	std::lock_guard lock(mutex_);
	std::vector<Forward> out;
	for (const auto& [port, e] : entries_) out.push_back(e.info);
	return out;
}

} // namespace ed::remote
