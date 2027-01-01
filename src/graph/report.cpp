// graphify's report.py (generate): GRAPH_REPORT.md, section for section and word for word, from the
// graph, its communities and the corpus scan. The analysis (god nodes, surprising connections,
// suggested questions) is run here, with graphify's defaults.
#include "graph/graph.hpp"
#include "graph/graph_internal.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>

namespace ed::graph {

using namespace detail;

std::string report(const ReportInput& in) {
	const Graph& g = *in.graph;
	static const Communities k_none;
	const Communities& comms = in.communities ? *in.communities : k_none;
	auto clabel = [&](size_t c) {
		return c < comms.labels.size() ? comms.labels[c] : "Community " + std::to_string(c);
	};

	size_t total_edges = 0, ext = 0, inf = 0, amb = 0;
	double inf_sum = 0;
	bool has_import = false;
	std::vector<uint32_t> ambiguous;
	std::vector<uint32_t> order = nx_edge_order(g);
	for (uint32_t e : order) {
		const Edge& d = g.edges()[e];
		++total_edges;
		if (d.confidence == conf::Extracted) ++ext;
		else if (d.confidence == conf::Inferred) {
			++inf;
			inf_sum += std::isfinite(d.confidence_score) ? d.confidence_score : 0.5;
		} else if (d.confidence == conf::Ambiguous) {
			++amb;
			ambiguous.push_back(e);
		}
		if (!has_import && (d.relation == rel::Imports || d.relation == rel::ImportsFrom)) has_import = true;
	}
	double total = static_cast<double>(total_edges ? total_edges : 1);
	long long ext_pct = py_round_int(static_cast<double>(ext) / total * 100);
	long long inf_pct = py_round_int(static_cast<double>(inf) / total * 100);
	long long amb_pct = py_round_int(static_cast<double>(amb) / total * 100);

	std::string root = in.scan_label;
	std::replace(root.begin(), root.end(), '\\', '/');
	std::string name = std::filesystem::path(root).filename().string();
	if (name.empty() || name == "." || name == "..") {
		std::error_code ec;
		name = std::filesystem::weakly_canonical(std::filesystem::path(root.empty() ? "." : root), ec).filename().string();
	}
	if (name.empty()) name = root;

	std::vector<std::string> lines;
	lines.push_back("# Graph Report - " + name + "  (" + in.date + ")");
	lines.push_back("");
	lines.push_back("## Corpus Check");
	if (in.corpus && !in.corpus->warning.empty()) {
		lines.push_back("- " + in.corpus->warning);
	} else {
		size_t files = in.corpus ? in.corpus->total_files : 0;
		size_t words = in.corpus ? in.corpus->total_words : 0;
		lines.push_back("- " + std::to_string(files) + " files \xc2\xb7 ~" + py_thousands(static_cast<long long>(words)) + " words");
		lines.push_back("- Verdict: corpus is large enough that graph structure adds value.");
	}

	std::vector<char> real(g.node_count());
	for (NodeIndex n = 0; n < g.node_count(); ++n)
		real[n] = g.node(n).file_type != "rationale" && !is_concept_node(g, n) && !is_file_node(g, n);
	std::vector<std::vector<NodeIndex>> creal(comms.members.size());
	size_t thin = 0;
	bool any_real = false;
	for (size_t c = 0; c < comms.members.size(); ++c) {
		for (NodeIndex n : comms.members[c])
			if (real[n]) creal[c].push_back(n);
		if (creal[c].size() < 3) ++thin;
		if (!creal[c].empty()) any_real = true;
	}
	size_t shown = comms.members.size() - thin;

	lines.push_back("");
	lines.push_back("## Summary");
	std::string summary = "- " + std::to_string(g.node_count()) + " nodes \xc2\xb7 " + std::to_string(g.edge_count()) +
		" edges \xc2\xb7 " + std::to_string(comms.members.size()) + " communities";
	if (thin) summary += " (" + std::to_string(shown) + " shown, " + std::to_string(thin) + " thin omitted)";
	lines.push_back(summary);
	std::string extraction = "- Extraction: " + std::to_string(ext_pct) + "% EXTRACTED \xc2\xb7 " + std::to_string(inf_pct) +
		"% INFERRED \xc2\xb7 " + std::to_string(amb_pct) + "% AMBIGUOUS";
	if (inf) extraction += " \xc2\xb7 INFERRED: " + std::to_string(inf) + " edges (avg confidence: " +
		py_repr(py_round(inf_sum / static_cast<double>(inf), 2)) + ")";
	lines.push_back(extraction);
	lines.push_back("- Token cost: 0 input \xc2\xb7 0 output");

	auto commit = g.meta.find("built_at_commit");
	if (commit != g.meta.end() && !commit->second.empty()) {
		lines.push_back("");
		lines.push_back("## Graph Freshness");
		lines.push_back("- Built from commit: `" + commit->second.substr(0, 8) + "`");
		lines.push_back("- Run `git rev-parse HEAD` and compare to check if the graph is stale.");
		lines.push_back("- Run `graphify update .` after code changes (no API cost).");
	}

	if (any_real) {
		lines.push_back("");
		lines.push_back("## Community Hubs (Navigation)");
		for (size_t c = 0; c < comms.members.size(); ++c)
			if (!creal[c].empty()) lines.push_back("- " + clabel(c));
	}

	lines.push_back("");
	lines.push_back("## God Nodes (most connected - your core abstractions)");
	size_t i = 1;
	for (const GodNode& gn : god_nodes(g, 10)) {
		const Node& d = g.node(gn.node);
		lines.push_back(std::to_string(i++) + ". `" + (d.label.empty() ? d.id : d.label) + "` - " +
			std::to_string(gn.degree) + " edges");
	}

	lines.push_back("");
	lines.push_back("## Surprising Connections (you probably didn't know these)");
	auto surprises = surprising_connections(g, comms, 5);
	if (!surprises.empty()) {
		for (const Surprise& s : surprises) {
			std::string relation = s.relation.empty() ? "related_to" : s.relation;
			std::string conf_tag = s.confidence.empty() ? "EXTRACTED" : s.confidence;
			std::string sem = relation == "semantically_similar_to" ? " [semantically similar]" : "";
			lines.push_back("- `" + s.source + "` --" + relation + "--> `" + s.target + "`  [" + conf_tag + "]" + sem);
			lines.push_back("  " + s.source_file + " \xe2\x86\x92 " + s.target_file + (s.note.empty() ? "" : "  _" + s.note + "_"));
		}
	} else {
		lines.push_back("- None detected - all connections are within the same source files.");
	}

	bool has_code = false, semantic = false;
	size_t raw_isolated = 0;
	std::vector<NodeIndex> isolated;
	for (NodeIndex n = 0; n < g.node_count(); ++n) {
		const std::string& ft = g.node(n).file_type;
		if (ft == "code") has_code = true;
		if (ft == "document" || ft == "paper" || ft == "image") semantic = true;
		if (g.degree(n) <= 1) {
			++raw_isolated;
			if (real[n] && !is_contains_only_ast_node(g, n)) isolated.push_back(n);
		}
	}
	if (has_code || has_import) {
		lines.push_back("");
		lines.push_back("## Import Cycles");
		auto cycles = find_import_cycles(g);
		if (cycles.empty()) lines.push_back("- None detected.");
		for (const auto& c : cycles) {
			std::string path;
			for (NodeIndex n : c) path += (path.empty() ? "" : " -> ") + (n == kNoNode ? std::string("?") : g.node(n).source_file);
			path += " -> " + (c[0] == kNoNode ? std::string("?") : g.node(c[0]).source_file);
			lines.push_back("- " + std::to_string(c.size()) + "-file cycle: `" + path + "`");
		}
	}

	lines.push_back("");
	lines.push_back("## Communities (" + std::to_string(comms.members.size()) + " total, " + std::to_string(thin) + " thin omitted)");
	for (size_t c = 0; c < comms.members.size(); ++c) {
		const auto& rn = creal[c];
		if (rn.empty() || rn.size() < 3) continue;
		std::string display;
		for (size_t k = 0; k < rn.size() && k < 8; ++k) {
			const Node& d = g.node(rn[k]);
			display += (k ? ", " : "") + (d.label.empty() ? d.id : d.label);
		}
		if (rn.size() > 8) display += " (+" + std::to_string(rn.size() - 8) + " more)";
		double score = c < comms.cohesion.size() ? comms.cohesion[c] : 0.0;
		lines.push_back("");
		lines.push_back("### Community " + std::to_string(c) + " - \"" + clabel(c) + "\"");
		lines.push_back("Cohesion: " + py_fixed(score, 2));
		lines.push_back("Nodes (" + std::to_string(rn.size()) + "): " + display);
	}

	if (!ambiguous.empty()) {
		lines.push_back("");
		lines.push_back("## Ambiguous Edges - Review These");
		for (uint32_t e : ambiguous) {
			NodeIndex a = g.edge_source(e), b = g.edge_target(e);
			if (b < a) std::swap(a, b);
			const Edge& d = g.edges()[e];
			lines.push_back("- `" + g.node(a).label + "` \xe2\x86\x92 `" + g.node(b).label + "`  [AMBIGUOUS]");
			lines.push_back("  " + d.source_file + " \xc2\xb7 relation: " + (d.relation.empty() ? "unknown" : d.relation));
		}
	}

	size_t gaps = isolated.size() + thin;
	if (gaps > 0 || amb_pct > 20) {
		lines.push_back("");
		lines.push_back("## Knowledge Gaps");
		if (!isolated.empty()) {
			std::string labels;
			for (size_t k = 0; k < isolated.size() && k < 5; ++k) {
				const Node& d = g.node(isolated[k]);
				labels += (k ? ", `" : "`") + (d.label.empty() ? d.id : d.label) + "`";
			}
			if (isolated.size() > 5) labels += " (+" + std::to_string(isolated.size() - 5) + " more)";
			lines.push_back("- **" + std::to_string(isolated.size()) + " isolated node(s):** " + labels);
			std::string reason = semantic ? "possible missing edges or undocumented components" : "possible missing edges";
			lines.push_back("  These have \xe2\x89\xa4" "1 connection - " + reason + ". (Counts symbols only; " +
				std::to_string(raw_isolated) + " node(s) total have \xe2\x89\xa4" "1 connection when file, concept and "
				"rationale nodes are included.)");
		}
		if (thin)
			lines.push_back("- **" + std::to_string(thin) + " thin communities (<3 nodes) omitted from report** \xe2\x80\x94 run `graphify query` to explore isolated nodes.");
		if (amb_pct > 20)
			lines.push_back("- **High ambiguity: " + std::to_string(amb_pct) + "% of edges are AMBIGUOUS.** Review the Ambiguous Edges section above.");
	}

	auto questions = suggest_questions(g, comms, 7);
	if (!questions.empty()) {
		lines.push_back("");
		lines.push_back("## Suggested Questions");
		if (questions.size() == 1 && questions[0].type == "no_signal") {
			lines.push_back("_" + questions[0].why + "_");
		} else {
			lines.push_back("_Questions this graph is uniquely positioned to answer:_");
			lines.push_back("");
			bool low = false;
			for (const auto& q : questions) {
				if (q.low_confidence) { low = true; continue; }
				if (q.question.empty()) continue;
				lines.push_back("- **" + q.question + "**");
				lines.push_back("  _" + q.why + "_");
			}
			if (low) {
				lines.push_back("");
				lines.push_back("### Low-confidence Hints");
				lines.push_back("_AMBIGUOUS edges \xe2\x80\x94 the extractor was unsure. Verify before acting on these._");
				lines.push_back("");
				for (const auto& q : questions) {
					if (!q.low_confidence || q.question.empty()) continue;
					lines.push_back("- **" + q.question + "**");
					lines.push_back("  _" + q.why + "_");
				}
			}
		}
	}

	std::string out;
	for (size_t k = 0; k < lines.size(); ++k) {
		if (k) out += '\n';
		out += lines[k];
	}
	return out;
}

} // namespace ed::graph
