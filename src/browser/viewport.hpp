// The browser view's geometry (src/browser/browser.cpp), pure so it can be tested: where the page
// is painted in the view, the page's viewport in CSS pixels, which screencast frames belong to the
// viewport currently applied (a frame of the previous size, still in flight after a resize, would
// be stretched into the new rect: the page seems to jump), and how a frame is put on the screen.
//
// Sharpness: Chrome renders the page for the screen's pixels (--force-device-scale-factor and the
// same deviceScaleFactor: headless Chrome otherwise sends 1x frames, stretched on a Retina screen
// or with the editor's UI scale) and the frame is drawn texel for pixel (Rdraw_image_pixels): no
// resampling at all. Only a zoom or a device fitted in the view scale the picture.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace ed::browser {

struct Viewport {
	float rect_x = 0, rect_y = 0, rect_w = 0, rect_h = 0; // where the page is painted in the view
	double css_w = 0, css_h = 0;                          // the page's viewport (CSS pixels)

	// what is sent to the page (`dsf` its device scale factor): the same key, nothing to send again
	std::string key(int device, float dsf) const {
		char buffer[128];
		std::snprintf(buffer, sizeof buffer, "%.0fx%.0f@%.2f:%.2f:%d:%.3f", css_w, css_h, rect_w, rect_h, device, dsf);
		return buffer;
	}
};

// the screen's pixels per CSS pixel: the window's scale without the editor's own UI scale (the
// page at 100% is the page a browser shows on that screen: 1 on Windows at 100%, 2 on a Retina
// screen, 1.25 / 1.5 at 125% / 150%), to the hundredth
inline float device_scale(float window_scale, float ui_scale) {
	const float s = window_scale / (ui_scale > 0 ? ui_scale : 1.0f);
	return s > 0 ? std::round(s * 100.0f) / 100.0f : 1.0f;
}

// the view `width` x `height` (logical units); a device of `device_w` x `device_h` CSS pixels (0:
// the view's size) fitted in it with a margin; `zoom` the page's zoom; `ratio` the logical units
// a CSS pixel takes at zoom 1 (the page's device scale / the window's scale: 1, or 1 / 1.15 with
// the UI 15% larger)
inline Viewport fit_viewport(float width, float height, int device_w, int device_h, float zoom, float ratio = 1.0f) {
	Viewport v;
	zoom = zoom > 0 ? zoom : 1.0f;
	ratio = ratio > 0 ? ratio : 1.0f;
	if (device_w == 0 || device_h == 0) {
		// whole CSS pixels, painted at their exact size (no fractional stretch of the frame)
		const double unit = static_cast<double>(zoom) * ratio;
		v.css_w = std::floor(width / unit + 1e-4);
		v.css_h = std::floor(height / unit + 1e-4);
		v.rect_w = static_cast<float>(v.css_w * unit);
		v.rect_h = static_cast<float>(v.css_h * unit);
	} else {
		const float margin = 16.0f;
		const float s = std::min((width - 2 * margin) / device_w, (height - 2 * margin) / device_h) * zoom;
		v.rect_w = std::max(1.0f, device_w * s);
		v.rect_h = std::max(1.0f, device_h * s);
		v.rect_x = std::round(std::max(0.0f, (width - v.rect_w) * 0.5f));
		v.rect_y = std::round(std::max(0.0f, (height - v.rect_h) * 0.5f));
		v.css_w = device_w;
		v.css_h = device_h;
	}
	return v;
}

// a frame of `frame_w` x `frame_h` pixels shows the viewport `css_w` x `css_h`: Chrome sends them
// at any scale (the device scale factor, or 1x in headless mode, or shrunk to maxWidth / maxHeight)
// but always with the viewport's proportions; a frame of another shape is of another viewport
inline bool frame_fits(int frame_w, int frame_h, double css_w, double css_h) {
	if (frame_w <= 0 || frame_h <= 0 || css_w <= 0 || css_h <= 0) return false;
	// the scale each side was rendered at; rounding to whole pixels moves it by at most a pixel
	const double sx = frame_w / css_w, sy = frame_h / css_h;
	const double tolerance = 1.5 / std::min(css_w, css_h) + 0.002;
	return std::fabs(sx - sy) <= std::max(sx, sy) * tolerance;
}

// the frame was rendered for exactly `css_w` x `css_h` CSS pixels at `dsf` device pixels each (a
// screencast frame rounds a fractional size up, a screenshot to the nearest pixel)
inline bool frame_native(int frame_w, int frame_h, double css_w, double css_h, float dsf) {
	if (frame_w <= 0 || frame_h <= 0 || css_w <= 0 || css_h <= 0 || dsf <= 0) return false;
	const double w = css_w * dsf, h = css_h * dsf;
	auto near = [](int got, double want) { return got >= std::floor(want - 1e-3) && got <= std::ceil(want + 1e-3); };
	return near(frame_w, w) && near(frame_h, h);
}

// how a frame is sampled: texel for pixel (nothing to filter), magnified (linear), or shrunk (mipmaps:
// a phone fitted in a small view, no shimmering)
enum class FrameFilter { Pixels, Linear, Mipmap };

// the frame `frame_w` x `frame_h` drawn in `rect_w` x `rect_h` logical units at `window_scale` device
// pixels each; `native`: rendered for the view's pixels (zoom 100%, no device, Chrome's scale = the page's)
inline FrameFilter frame_filter(bool native, int frame_w, int frame_h, float rect_w, float rect_h, float window_scale) {
	if (native) return FrameFilter::Pixels;
	const double sx = rect_w * window_scale / std::max(1, frame_w), sy = rect_h * window_scale / std::max(1, frame_h);
	return std::min(sx, sy) < 0.9 ? FrameFilter::Mipmap : FrameFilter::Linear;
}

// two RGBA pictures of `count` pixels show the same page: their brightness never differs by more
// than `tolerance` (JPEG at quality 90 moves it by ~25 at most, its colors far more: they are
// stored at half resolution); the frame Chrome sends right after each screenshot is the picture
// just taken, again, in JPEG (shown, it would undo the sharp one and ask for another, forever)
inline bool same_picture(const uint8_t* a, const uint8_t* b, size_t count, int tolerance = 48) {
	for (size_t i = 0; i < count; ++i, a += 4, b += 4) {
		const int la = a[0] * 2 + a[1] * 5 + a[2], lb = b[0] * 2 + b[1] * 5 + b[2]; // luma x 8
		if (la - lb > tolerance * 8 || lb - la > tolerance * 8) return false;
	}
	return true;
}

} // namespace ed::browser
