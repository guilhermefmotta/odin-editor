// A few worker threads over a queue, for the remote server and the LocalHost (pure code: the
// editor's run_async needs Raven, the server has none). Threads start on demand, up to `max`.
#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace ed::remote {

class WorkPool {
public:
	explicit WorkPool(unsigned max_threads = 4) : max_(max_threads == 0 ? 1 : max_threads) {}
	~WorkPool() {
		{
			std::lock_guard lock(mutex_);
			quit_ = true;
		}
		ready_.notify_all();
		for (std::thread& t : threads_)
			if (t.joinable()) t.join();
	}
	WorkPool(const WorkPool&) = delete;
	WorkPool& operator=(const WorkPool&) = delete;

	void post(std::function<void()> task) {
		{
			std::lock_guard lock(mutex_);
			queue_.push_back(std::move(task));
			if (idle_ == 0 && threads_.size() < max_) threads_.emplace_back([this] { work(); });
		}
		ready_.notify_one();
	}

private:
	void work() {
		std::unique_lock lock(mutex_);
		for (;;) {
			++idle_;
			ready_.wait(lock, [this] { return quit_ || !queue_.empty(); });
			--idle_;
			if (quit_ && queue_.empty()) return;
			std::function<void()> task = std::move(queue_.front());
			queue_.pop_front();
			lock.unlock();
			task();
			lock.lock();
		}
	}

	const unsigned max_;
	std::mutex mutex_;
	std::condition_variable ready_;
	std::deque<std::function<void()>> queue_;
	std::vector<std::thread> threads_;
	unsigned idle_ = 0;
	bool quit_ = false;
};

} // namespace ed::remote
