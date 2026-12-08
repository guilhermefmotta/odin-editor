// The browser view's frames (src/browser/browser.cpp), from the DevTools socket to the texture:
// a screencast frame (JPEG) or a lossless capture (PNG) arrives on the socket's reader thread as
// base64, is decoded on a worker and handed to the UI thread, which uploads it. Pure (no Raven:
// the decoder, the worker and the UI wake-up are hooks) so it is tested with threads and fakes.
//
// Never heavier than the screen: one frame waits to be decoded (a newer one replaces it, its ack
// kept), one decode at a time, one decoded picture waits for the UI (a newer one replaces it).
// Chrome sends the next frame only once the previous ones are acknowledged, and they are
// acknowledged with take() (the UI thread paces the acks to the display's rate): nothing queues.
//
// Chrome sends each lossless capture again as a screencast frame, at once (before or after the
// capture itself): that copy is not shown (it would replace the sharp picture by its JPEG and ask
// for another capture, forever); the comparisons that tell it happen on the worker too.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace ed::browser {

// RGBA, w x h: in `rgba`, or in a buffer of the decoder's own (`owned`: Raven's, handed to the
// texture without a copy when the picture is not needed any more)
struct Frame {
	std::vector<uint8_t> rgba;
	std::unique_ptr<uint8_t, void (*)(uint8_t*)> owned{ nullptr, nullptr };
	int w = 0, h = 0;
	const uint8_t* pixels() const { return owned ? owned.get() : rgba.data(); }
	bool valid() const { return w > 0 && h > 0 && (owned || rgba.size() >= static_cast<size_t>(w) * h * 4); }
	size_t bytes() const { return w > 0 && h > 0 ? static_cast<size_t>(w) * h * 4 : 0; }
};
using FramePtr = std::shared_ptr<const Frame>;

struct FrameHooks {
	// base64 (a JPEG / PNG) -> RGBA; false when it is not a picture (any thread)
	std::function<bool(std::string_view base64, Frame& out)> decode;
	// runs `task` on a worker thread
	std::function<void(std::function<void()>)> run;
	// something waits for take() (called once until take() is called; any thread)
	std::function<void()> ready;
	// seconds, monotonic
	std::function<double()> clock;
};

class FramePipe : public std::enable_shared_from_this<FramePipe> {
public:
	explicit FramePipe(FrameHooks hooks) : hooks_(std::move(hooks)) {}
	FramePipe(const FramePipe&) = delete;
	FramePipe& operator=(const FramePipe&) = delete;

	// --- the socket's thread
	// a screencast frame; `ack` its sessionId (acknowledged once consumed: see take())
	void push_frame(std::string base64, int ack);
	// the answer to a capture begin_shot() numbered `shot` ("" when it failed)
	void push_shot(std::string base64, int shot);

	// --- the UI thread
	struct Out {
		FramePtr frame;          // the picture to show (null: none)
		bool cast = false;       // a screencast frame (the page moved), not a lossless capture
		bool hold = false;       // a frame waits for the capture: release_held() if it is late
		std::vector<int> acks;   // the frames to acknowledge now (shown or dropped)
	};
	Out take();
	// the viewport just sent to the page (its frames of another shape are of the size before)
	void set_viewport(double css_w, double css_h);
	// a lossless capture is about to be asked for: its number (0: one is already on its way)
	int begin_shot();
	// the capture is late: the frame held meanwhile is shown
	void release_held();
	// the screencast stopped or starts again: what waits is dropped (its acks with it)
	void reset();
	// the tab is gone: nothing is decoded or announced any more (decodes under way are dropped)
	void close();

	// screencast frames shown so far (a capture is only worth taking when it changed)
	int cast_frames() const;
	struct Stats {
		int received = 0, frames = 0, decoded = 0, dropped = 0, echoes = 0, delivered = 0, max_decoding = 0;
	};
	Stats stats() const;
	// the bytes of the pictures and messages it holds (tests: it never grows with the frame rate)
	size_t held_bytes() const;

private:
	struct Item {
		std::string data;
		int ack = -1;   // a screencast frame's
		int shot = 0;   // a capture's number
		double arrived = 0;
		bool present = false;
	};
	void pump(std::unique_lock<std::mutex>& lock);
	void work();
	void process(Item& item, FramePtr picture, uint64_t generation);
	bool fits(const Frame& f) const;
	void deliver(FramePtr f, bool cast);
	void notify(std::unique_lock<std::mutex>& lock);

	FrameHooks hooks_;
	mutable std::mutex mutex_;
	std::condition_variable idle_;
	bool closed_ = false, busy_ = false, notified_ = false;
	int decoding_ = 0;
	uint64_t generation_ = 0; // reset() / close(): a decode under way is of the time before
	Item frame_, shot_item_;  // waiting to be decoded (one of each)
	uint64_t frame_seq_ = 0, shot_seq_ = 0, seq_ = 0;
	// for the UI
	FramePtr ready_;
	bool ready_cast_ = false, hold_ = false;
	std::vector<int> acks_;
	// the state of the pictures (see browser.cpp: take_frame)
	double css_w_ = 0, css_h_ = 0, applied_at_ = -1e9;
	int shot_ = 0, shot_cast_ = 0, cast_frames_ = 0;
	bool shot_pending_ = false;
	double shot_at_ = -1e9;
	FramePtr held_;     // a frame that came while the capture was taken
	FramePtr refined_;  // the last capture shown, until Chrome's copy of it comes
	double echo_until_ = 0;
	Stats stats_;
};

} // namespace ed::browser
