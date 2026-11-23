// Paste stress test: does any frame break when a lot of text arrives at once?
//
// A window the size of the editor with a TextEditor in the code font, C syntax
// on. For 10k, 100k and 1M characters of realistic C code, twice each:
//   paste   the text goes to the clipboard and Mod+V is injected (the user's path)
//   insert  Rtext_editor_insert_text (the program's path: replace all, LSP edits)
// then: frames after the paste, scrolling to the end, typing 200 characters one
// by one. Every frame is timed (wall clock, vsync off) and its layout / paint /
// render times are read from Raven.
//
// Fails (exit 1) when, for 10k or 100k characters, the paste or the CPU work
// of any later frame takes more than 33 ms (two frames at 60 Hz). The wall
// clock is reported too; it includes the wait for the display, which some
// drivers (MoltenVK) keep even with vsync off. 1M is reported, not judged.
//
//   perf_paste [--sizes 10000,100000] [--budget-ms 33] [--frames 30]
#include <Raven.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point start) {
	return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

void on_error(RError code, RSeverity severity, const char* detail) {
	if (severity >= R_SEVERITY_ERROR) std::fprintf(stderr, "[Raven] %s: %s\n", Rerror_to_string(code), detail);
}

// Realistic C: functions, structs, comments, strings, nesting, long and short lines.
std::string make_code(size_t size) {
	static const char* const chunk =
		"/* Renderer: batches draw calls by material and uploads them once per frame. */\n"
		"typedef struct Batch {\n"
		"\tuint32_t material_id;\n"
		"\tuint32_t instance_count;\n"
		"\tfloat transforms[64][16];\n"
		"} Batch;\n"
		"\n"
		"static int batch_push(Batch* batch, const float* transform, const char* label) {\n"
		"\tif (batch->instance_count >= 64) {\n"
		"\t\tfprintf(stderr, \"batch %u full while adding \\\"%s\\\"\\n\", batch->material_id, label);\n"
		"\t\treturn -1; // the caller flushes and retries\n"
		"\t}\n"
		"\tmemcpy(batch->transforms[batch->instance_count++], transform, sizeof(float) * 16);\n"
		"\tfor (int i = 0; i < 16; i++) { if (transform[i] != transform[i]) return -2; /* NaN */ }\n"
		"\treturn (int)batch->instance_count;\n"
		"}\n\n";
	std::string out;
	out.reserve(size + 1024);
	int n = 0;
	while (out.size() < size) {
		std::string piece = chunk;
		// unique names so nothing is trivially repeated
		const std::string suffix = "_" + std::to_string(n++);
		size_t at;
		while ((at = piece.find("batch_push(")) != std::string::npos) piece.replace(at, 10, "batch_push" + suffix);
		out += piece;
	}
	out.resize(size);
	// end on a full line
	if (!out.empty() && out.back() != '\n') out.back() = '\n';
	return out;
}

struct FrameReport {
	std::vector<double> wall; // ms per frame
	double worst_layout = 0, worst_paint = 0, worst_render = 0;
	// the work of the frame on the CPU: wall time minus the wait for the display
	// (MoltenVK and some drivers keep presenting in FIFO even with vsync off)
	double worst_cpu = 0;

	void add(double ms, const RFrameStats& stats) {
		wall.push_back(ms);
		worst_layout = std::max(worst_layout, stats.layout_ms);
		worst_paint = std::max(worst_paint, stats.paint_ms);
		worst_render = std::max(worst_render, stats.render_ms);
		worst_cpu = std::max(worst_cpu, std::max(0.0, ms - stats.render_ms));
	}
	double worst() const { return wall.empty() ? 0.0 : *std::max_element(wall.begin(), wall.end()); }
	double median() const {
		if (wall.empty()) return 0.0;
		std::vector<double> sorted = wall;
		std::sort(sorted.begin(), sorted.end());
		return sorted[sorted.size() / 2];
	}
};

double frame(Rid window, FrameReport& report) {
	const auto start = Clock::now();
	Rwindow_request_redraw(window);
	Rdraw_frame();
	const double ms = ms_since(start);
	RFrameStats stats{};
	Rwindow_get_frame_stats(window, &stats);
	report.add(ms, stats);
	return ms;
}

Ruint primary_mod() {
#ifdef __APPLE__
	return R_MOD_SUPER;
#else
	return R_MOD_CTRL;
#endif
}

Rid load_code_font() {
	namespace fs = std::filesystem;
	std::vector<fs::path> candidates;
#ifdef EDITOR_FONT_DIR
	candidates.emplace_back(fs::path(EDITOR_FONT_DIR) / "FiraCode-Regular.ttf");
#endif
	candidates.emplace_back("ui/fonts/FiraCode-Regular.ttf");
	std::error_code error;
	for (const auto& path : candidates) {
		if (fs::exists(path, error)) {
			const Rid font = Rfont_create_from_file(path.generic_string().c_str());
			// PERF_LIGATURES=0 measures without the OpenType substitutions (on by default, as in the editor)
			const char* ligatures = std::getenv("PERF_LIGATURES");
			if (font != R_INVALID_ID && !(ligatures && ligatures[0] == '0')) Rfont_set_features(font, "calt,liga");
			if (font != R_INVALID_ID) return font;
		}
	}
	return Rfont_get_monospace();
}

struct Result {
	size_t size = 0;
	const char* method = "";
	double paste_ms = 0;        // the call itself (paste key / insert)
	double first_frame_ms = 0;  // the frame that shows it
	FrameReport after, scroll, typing;
	int lines = 0;
	bool text_ok = false;
};

void print(const Result& r) {
	std::printf("%8zu chars %-6s | paste %7.2f ms | first frame %6.2f ms | after: wall worst %6.2f median %5.2f, cpu worst %5.2f "
				"(layout %4.2f paint %4.2f render %5.2f) | scroll wall %6.2f cpu %5.2f | typing wall %6.2f median %5.2f cpu %5.2f | %d lines%s\n",
		r.size, r.method, r.paste_ms, r.first_frame_ms, r.after.worst(), r.after.median(), r.after.worst_cpu, r.after.worst_layout,
		r.after.worst_paint, r.after.worst_render, r.scroll.worst(), r.scroll.worst_cpu, r.typing.worst(), r.typing.median(),
		r.typing.worst_cpu, r.lines, r.text_ok ? "" : "  TEXT MISMATCH");
}

Result run_case(Rid window, Rid editor, const std::string& code, bool via_clipboard, int frames) {
	Result r;
	r.size = code.size();
	r.method = via_clipboard ? "paste" : "insert";
	Rtext_editor_set_text(editor, "");
	Rwidget_focus(editor);
	FrameReport warmup;
	for (int i = 0; i < 3; ++i) frame(window, warmup);

	auto start = Clock::now();
	if (via_clipboard) {
		Rclipboard_set_text(code.c_str());
		Rwindow_inject_key(window, R_KEY_V, R_TRUE, primary_mod());
		Rwindow_inject_key(window, R_KEY_V, R_FALSE, primary_mod());
	} else {
		Rtext_editor_insert_text(editor, code.c_str());
	}
	r.paste_ms = ms_since(start);
	FrameReport first;
	r.first_frame_ms = frame(window, first);
	// the injected key may be handled during the frame: count it in the paste then
	if (via_clipboard) r.paste_ms += r.first_frame_ms;

	r.text_ok = Rtext_editor_get_length(editor) == static_cast<int>(code.size());
	r.lines = Rtext_editor_get_line_count(editor);
	for (int i = 0; i < frames; ++i) frame(window, r.after);

	// scroll through the document: top, middle, end
	const int last = r.lines - 1;
	for (int step = 0; step <= 8; ++step) {
		const int line = last * step / 8;
		Rtext_editor_set_cursor(editor, line, 0);
		Rtext_editor_scroll_to_line(editor, line);
		frame(window, r.scroll);
	}

	// typing at the end, one character per frame
	Rtext_editor_set_cursor(editor, last, 0);
	const char* typed = "for (int k = 0; k < count; k++) { total += values[k]; } ";
	for (int i = 0; i < 200; ++i) {
		const char c[2] = { typed[i % std::strlen(typed)], 0 };
		Rwindow_inject_text(window, c);
		frame(window, r.typing);
	}
	return r;
}

std::vector<size_t> parse_sizes(const char* text) {
	std::vector<size_t> sizes;
	while (text && *text) {
		sizes.push_back(static_cast<size_t>(std::strtoull(text, nullptr, 10)));
		text = std::strchr(text, ',');
		if (text) ++text;
	}
	return sizes;
}

} // namespace

int main(int argc, char** argv) {
	std::vector<size_t> sizes = { 10000, 100000, 1000000 };
	double budget_ms = 33.0;
	int frames = 30;
	for (int i = 1; i + 1 < argc; ++i) {
		if (std::strcmp(argv[i], "--sizes") == 0) sizes = parse_sizes(argv[++i]);
		else if (std::strcmp(argv[i], "--budget-ms") == 0) budget_ms = std::atof(argv[++i]);
		else if (std::strcmp(argv[i], "--frames") == 0) frames = std::atoi(argv[++i]);
	}

	RInitDesc desc{};
	desc.backend = R_BACKEND_VULKAN;
	desc.app_name = "perf_paste";
	desc.disable_vsync = R_TRUE; // measure the work, not the display's refresh
	Rerror_set_callback(on_error);
	if (!Rinit_ex(&desc)) {
		std::fprintf(stderr, "perf_paste: cannot start Raven (no Vulkan driver?)\n");
		return 2;
	}
	const Rid window = Rwindow_create("perf_paste", 1440, 900, 0);
	const Rid editor = Rtext_editor_create(nullptr);
	Rwindow_set_content(window, editor);
	Rtext_editor_set_line_numbers(editor, R_TRUE);
	Rtext_editor_set_language(editor, "C");
	Rtext_editor_set_font(editor, load_code_font(), 14.0f);

	std::printf("perf_paste: frame budget %.1f ms (judged for sizes <= 100k)\n", budget_ms);
	bool failed = false;
	for (size_t size : sizes) {
		const std::string code = make_code(size);
		for (int method = 0; method < 2; ++method) {
			const Result r = run_case(window, editor, code, method == 0, frames);
			print(r);
			if (!r.text_ok) failed = true;
			if (size <= 100000) {
				// judged: the paste itself and the CPU work of every frame after it
				const double cpu = std::max({ r.paste_ms, r.after.worst_cpu, r.scroll.worst_cpu, r.typing.worst_cpu });
				const double wall = std::max({ r.after.worst(), r.scroll.worst(), r.typing.worst() });
				if (cpu > budget_ms) {
					std::printf("  FAIL: %.2f ms of work in one frame (> %.1f ms)\n", cpu, budget_ms);
					failed = true;
				} else if (wall > budget_ms) {
					std::printf("  note: a frame took %.2f ms on the wall clock, waiting for the display (cpu %.2f ms)\n", wall, cpu);
				}
			}
		}
	}
	Rshutdown();
	std::printf(failed ? "perf_paste: FAILED\n" : "perf_paste: OK\n");
	return failed ? 1 : 0;
}
