#include "browser/frames.hpp"

#include "browser/viewport.hpp"

#include <algorithm>
#include <chrono>

namespace ed::browser {

namespace {
bool same_frame(const Frame& a, const Frame& b) {
	return a.w == b.w && a.h == b.h && same_picture(a.pixels(), b.pixels(), static_cast<size_t>(a.w) * a.h);
}
} // namespace

void FramePipe::push_frame(std::string base64, int ack) {
	std::unique_lock lock(mutex_);
	if (closed_) return;
	++stats_.received;
	++stats_.frames;
	// the frame not decoded yet is never shown: a newer one is (it is acknowledged with the next take())
	if (frame_.present) {
		acks_.push_back(frame_.ack);
		++stats_.dropped;
	}
	frame_ = Item{ std::move(base64), ack, 0, hooks_.clock(), true };
	frame_seq_ = ++seq_;
	pump(lock);
}

void FramePipe::push_shot(std::string base64, int shot) {
	std::unique_lock lock(mutex_);
	if (closed_) return;
	++stats_.received;
	shot_item_ = Item{ std::move(base64), -1, shot, hooks_.clock(), true };
	shot_seq_ = ++seq_;
	pump(lock);
}

void FramePipe::pump(std::unique_lock<std::mutex>& lock) {
	if (busy_ || closed_ || (!frame_.present && !shot_item_.present)) return;
	busy_ = true;
	auto self = shared_from_this();
	lock.unlock();
	hooks_.run([self] { self->work(); });
}

void FramePipe::work() {
	for (;;) {
		Item item;
		uint64_t generation = 0;
		{
			std::lock_guard lock(mutex_);
			Item* next = nullptr;
			if (!closed_) {
				// in the order they came
				if (frame_.present && (!shot_item_.present || frame_seq_ < shot_seq_)) next = &frame_;
				else if (shot_item_.present) next = &shot_item_;
			}
			if (!next) {
				busy_ = false;
				return;
			}
			item = std::move(*next);
			*next = Item{};
			generation = generation_;
			++decoding_;
			stats_.max_decoding = std::max(stats_.max_decoding, decoding_);
		}
		auto picture = std::make_shared<Frame>();
		const bool ok = !item.data.empty() && hooks_.decode && hooks_.decode(item.data, *picture) && picture->valid();
		std::string().swap(item.data);
		{
			std::lock_guard lock(mutex_);
			--decoding_;
			if (ok) ++stats_.decoded;
		}
		idle_.notify_all();
		process(item, ok ? std::move(picture) : nullptr, generation);
	}
}

bool FramePipe::fits(const Frame& f) const {
	// a frame of the viewport before a resize (still in flight) would be stretched into the new
	// rect: the page would jump; Chrome's next frames have the new size (after a while, any frame)
	return frame_fits(f.w, f.h, css_w_, css_h_) || hooks_.clock() - applied_at_ >= 1.0;
}

void FramePipe::deliver(FramePtr f, bool cast) {
	if (ready_) ++stats_.dropped; // the UI did not take the one before: never shown
	ready_ = std::move(f);
	ready_cast_ = cast;
	if (cast) ++cast_frames_;
	++stats_.delivered;
}

void FramePipe::notify(std::unique_lock<std::mutex>& lock) {
	if (notified_ || closed_ || !hooks_.ready || (!ready_ && acks_.empty() && !hold_)) return;
	notified_ = true;
	auto ready = hooks_.ready;
	lock.unlock();
	ready();
}

void FramePipe::process(Item& it, FramePtr picture, uint64_t generation) {
	std::unique_lock lock(mutex_);
	if (closed_ || generation != generation_) return;
	if (it.ack < 0) {
		// a capture: the one asked for last (not another one since, the frames restarted)
		if (!shot_pending_ || it.shot != shot_) return;
		shot_pending_ = false;
		const bool ok = picture && fits(*picture);
		if (held_) {
			// a frame came while the picture was taken: the copy of it, or a change after it
			FramePtr held = std::move(held_);
			held_.reset();
			hold_ = false;
			lock.unlock();
			const bool same = ok && same_frame(*picture, *held);
			lock.lock();
			if (closed_ || generation != generation_) return;
			if (same) deliver(std::move(picture), false);
			else deliver(std::move(held), true);
			return notify(lock);
		}
		// older than a frame shown since it was asked for
		if (!ok || shot_cast_ != cast_frames_) return;
		refined_ = picture;
		echo_until_ = it.arrived + 0.15;
		deliver(std::move(picture), false);
		return notify(lock);
	}
	// a screencast frame: acknowledged with the next take(), shown or not
	acks_.push_back(it.ack);
	if (picture && fits(*picture)) {
		if (shot_pending_) {
			held_ = std::move(picture); // decided when the capture comes
			hold_ = true;
		} else {
			bool echo = false;
			if (refined_ && it.arrived <= echo_until_) {
				FramePtr refined = refined_;
				lock.unlock();
				echo = same_frame(*picture, *refined);
				lock.lock();
				if (closed_ || generation != generation_) return;
			}
			refined_.reset();
			if (echo) ++stats_.echoes;
			else deliver(std::move(picture), true);
		}
	}
	notify(lock);
}

FramePipe::Out FramePipe::take() {
	std::lock_guard lock(mutex_);
	Out out;
	out.frame = std::move(ready_);
	ready_.reset();
	out.cast = ready_cast_;
	out.hold = hold_;
	out.acks.swap(acks_);
	hold_ = false;
	notified_ = false;
	return out;
}

void FramePipe::set_viewport(double css_w, double css_h) {
	std::lock_guard lock(mutex_);
	css_w_ = css_w;
	css_h_ = css_h;
	applied_at_ = hooks_.clock();
}

int FramePipe::begin_shot() {
	std::lock_guard lock(mutex_);
	if (closed_ || (shot_pending_ && hooks_.clock() - shot_at_ < 1.0)) return 0;
	shot_pending_ = true;
	shot_at_ = hooks_.clock();
	shot_cast_ = cast_frames_;
	return ++shot_;
}

void FramePipe::release_held() {
	std::unique_lock lock(mutex_);
	if (closed_ || !held_) return;
	shot_pending_ = false;
	hold_ = false;
	FramePtr held = std::move(held_);
	held_.reset();
	deliver(std::move(held), true);
	notify(lock);
}

void FramePipe::reset() {
	std::lock_guard lock(mutex_);
	++generation_;
	frame_ = Item{};
	shot_item_ = Item{};
	acks_.clear();
	ready_.reset();
	held_.reset();
	refined_.reset();
	hold_ = false;
	shot_pending_ = false;
}

void FramePipe::close() {
	std::unique_lock lock(mutex_);
	closed_ = true;
	++generation_;
	frame_ = Item{};
	shot_item_ = Item{};
	acks_.clear();
	ready_.reset();
	held_.reset();
	refined_.reset();
	// a decode under way ends before what it would call goes (Raven's decoder, at shutdown)
	idle_.wait_for(lock, std::chrono::seconds(2), [this] { return decoding_ == 0; });
}

int FramePipe::cast_frames() const {
	std::lock_guard lock(mutex_);
	return cast_frames_;
}

FramePipe::Stats FramePipe::stats() const {
	std::lock_guard lock(mutex_);
	return stats_;
}

size_t FramePipe::held_bytes() const {
	std::lock_guard lock(mutex_);
	size_t n = frame_.data.size() + shot_item_.data.size();
	for (const FramePtr* f : { &ready_, &held_, &refined_ })
		if (*f) n += (*f)->bytes();
	return n;
}

} // namespace ed::browser
