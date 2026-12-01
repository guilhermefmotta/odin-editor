#include "remote/remote_pty.hpp"

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <mutex>

namespace ed::remote {

namespace {

struct Shared {
	std::mutex mutex;
	std::condition_variable cv;
	std::string buffer;
	bool eof = false;
};

class HostPty final : public Pty {
public:
	HostPty(std::shared_ptr<Shared> shared, std::shared_ptr<ProcessHandle> handle) : shared_(std::move(shared)), handle_(std::move(handle)) {}
	~HostPty() override { hang_up(); }

	ReadResult read(char* buffer, size_t size, int timeout_ms) override {
		std::unique_lock lock(shared_->mutex);
		shared_->cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return shared_->eof || !shared_->buffer.empty(); });
		const size_t n = std::min(size, shared_->buffer.size());
		std::copy_n(shared_->buffer.data(), n, buffer);
		shared_->buffer.erase(0, n);
		const bool eof = shared_->eof && shared_->buffer.empty();
		lock.unlock();
		if (n && handle_) handle_->consumed(n); // the terminal took it: more may come
		return { n, eof && n == 0 };
	}
	bool write(std::string_view data) override { return handle_ && handle_->write(data); }
	void resize(int rows, int cols) override {
		if (handle_) handle_->resize(rows, cols);
	}
	void hang_up() override {
		if (handle_) handle_->kill();
		{
			std::lock_guard lock(shared_->mutex);
			shared_->eof = true;
		}
		shared_->cv.notify_all();
	}

private:
	std::shared_ptr<Shared> shared_;
	std::shared_ptr<ProcessHandle> handle_;
};

} // namespace

namespace {
std::unique_ptr<Pty> host_pty(const std::function<std::shared_ptr<ProcessHandle>(SpawnCallbacks)>& start) {
	auto shared = std::make_shared<Shared>();
	auto push = [shared](std::string_view data, bool end) {
		{
			std::lock_guard lock(shared->mutex);
			shared->buffer.append(data);
			if (end) shared->eof = true;
		}
		shared->cv.notify_all();
	};
	SpawnCallbacks cb;
	cb.on_output = [push](std::string_view data) { push(data, false); };
	cb.on_exit = [push](int) { push({}, true); };
	cb.on_error = [push](const Error& e) {
		push("\r\n\x1b[31m[" + (e.code == "DISCONNECTED" ? std::string("connection lost") : e.message) + "]\x1b[0m\r\n", true);
	};
	std::shared_ptr<ProcessHandle> handle = start(std::move(cb));
	if (!handle) return nullptr;
	return std::make_unique<HostPty>(shared, std::move(handle));
}
} // namespace

std::unique_ptr<Pty> spawn_pty(const std::shared_ptr<Host>& host, SpawnSpec spec) {
	if (!host) return nullptr;
	spec.pty = true;
	return host_pty([&](SpawnCallbacks cb) { return host->spawn(std::move(spec), std::move(cb)); });
}

std::unique_ptr<Pty> attach_pty(const std::shared_ptr<Host>& host, const std::string& session, int rows, int cols) {
	if (!host) return nullptr;
	return host_pty([&](SpawnCallbacks cb) { return host->attach(session, rows, cols, std::move(cb)); });
}

} // namespace ed::remote
