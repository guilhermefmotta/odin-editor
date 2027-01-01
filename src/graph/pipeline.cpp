// The whole pipeline, as graphify's `graphify update` runs it on code: detect -> extract ->
// build -> cluster -> report, and the two files it writes (graph.json, GRAPH_REPORT.md).
#include "graph/graph.hpp"

#include <chrono>
#include <ctime>
#include <fstream>
#include <system_error>

namespace ed::graph {

namespace {

std::string today() {
	std::time_t now = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &now);
#else
	localtime_r(&now, &tm);
#endif
	char buf[16];
	std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
	return buf;
}

bool write_file(const std::filesystem::path& path, const std::string& text, std::string* error) {
	// a temporary beside it, then renamed: a reader never sees half a file
	std::filesystem::path tmp = path;
	tmp += ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) {
			if (error) *error = "cannot write " + tmp.string();
			return false;
		}
		out.write(text.data(), static_cast<std::streamsize>(text.size()));
		if (!out) {
			if (error) *error = "cannot write " + tmp.string();
			return false;
		}
	}
	std::error_code ec;
	std::filesystem::rename(tmp, path, ec);
	if (ec) {
		std::filesystem::remove(path, ec);
		std::filesystem::rename(tmp, path, ec);
	}
	if (ec) {
		if (error) *error = "cannot replace " + path.string() + ": " + ec.message();
		return false;
	}
	return true;
}

} // namespace

Result run(const std::filesystem::path& root, const DetectOptions& options, unsigned threads) {
	auto start = std::chrono::steady_clock::now();
	Result result;
	result.corpus = detect(root, options);
	Extraction extraction = extract(root, result.corpus.code, threads);
	result.graph = build(extraction);
	result.communities = cluster(result.graph);
	ReportInput input;
	input.graph = &result.graph;
	input.communities = &result.communities;
	input.corpus = &result.corpus;
	input.scan_label = root.string();
	input.date = today();
	result.report = report(input);
	result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	return result;
}

bool write_outputs(const Result& result, const std::filesystem::path& out_dir, std::string* error) {
	std::error_code ec;
	std::filesystem::create_directories(out_dir, ec);
	if (ec) {
		if (error) *error = "cannot create " + out_dir.string() + ": " + ec.message();
		return false;
	}
	return write_file(out_dir / "graph.json", to_json(result.graph), error) &&
		write_file(out_dir / "GRAPH_REPORT.md", result.report, error);
}

} // namespace ed::graph
