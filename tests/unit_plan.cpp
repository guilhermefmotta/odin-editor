// Plan Review, the pure part (src/plan/plan_model): sections and anchoring, the line diff and the
// user-edit message, the trail from a planner's conversation, evidence per section, plan files by
// their path, ACP plans as markdown, the grill's answer parsed, versions and the JSON kept.
#include "plan/plan_model.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                    \
	do {                                                                    \
		++g_checks;                                                         \
		if (!(condition)) {                                                 \
			++g_failures;                                                   \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                   \
	} while (0)

using namespace ed;
using namespace ed::plan;

const char* kPlan = "# Parser fix\n"
					"Intro line.\n"
					"\n"
					"## 1. Context\n"
					"The bug is in `src/parser.c:42` and src/lexer.h.\n"
					"```\n# not a heading\n```\n"
					"## Steps\n"
					"- change parse_expr\n"
					"- update tests/test_parser.py\n"
					"## Rollout\n"
					"Ship it behind a flag, see https://example.com/x.md.\n";

void test_sections() {
	const auto s = parse_sections(kPlan);
	CHECK(s.size() == 4);
	CHECK(s[0].heading == "Parser fix" && s[0].level == 1 && s[0].line_begin == 0);
	CHECK(s[1].heading == "1. Context" && s[1].level == 2);
	CHECK(s[1].body.find("# not a heading") != std::string::npos); // fenced code is no heading
	CHECK(s[2].heading == "Steps");
	CHECK(s[3].line_end == 13);
	CHECK(section_at_line(s, 0) == 0);
	CHECK(section_at_line(s, 5) == 1);
	CHECK(section_at_line(s, 12) == 3);
	CHECK(find_section(s, "Context") == 1);         // numbering ignored
	CHECK(find_section(s, "step 2: steps") == 2);   // "step 2" goes
	CHECK(find_section(s, "rollout plan") == 3);    // contains
	CHECK(find_section(s, "Nothing like it") == -1);
	CHECK(plan_title(kPlan) == "Parser fix");
	CHECK(plan_title("no heading here\nmore") == "no heading here");
	const auto pre = parse_sections("Just text\n## A\nx\n");
	CHECK(pre.size() == 2 && pre[0].heading.empty() && pre[0].name() == "Overview");
	CHECK(find_section(pre, "Overview") == 0);
	CHECK(normalize_heading("2. Roll-out plan!") == "roll out plan");
}

void test_diff() {
	CHECK(unified_diff("a\nb\n", "a\nb\n", "x", "y").empty());
	CHECK(same_text("a  \nb\n\n", "a\nb"));
	CHECK(!same_text("a\nb", "a\nc"));
	const std::string d = unified_diff("one\ntwo\nthree\nfour\nfive\nsix\n", "one\ntwo\nTHREE\nfour\nfive\nsix\nseven\n", "v1", "v2", 1);
	CHECK(d.starts_with("--- v1\n+++ v2\n"));
	CHECK(d.find("-three\n+THREE\n") != std::string::npos);
	CHECK(d.find("+seven\n") != std::string::npos);
	CHECK(d.find("@@ -2,3 +2,3 @@") != std::string::npos);
	CHECK(d.find(" one\n") == std::string::npos); // outside the context
	CHECK(diff_stat("a\nb\n", "a\nc\nd\n") == "+2 \xE2\x88\x92" "1");
	// the cap
	std::string big_a, big_b;
	for (int i = 0; i < 300; ++i) {
		big_a += "line " + std::to_string(i) + "\n";
		big_b += "LINE " + std::to_string(i) + "\n";
	}
	const std::string capped = unified_diff(big_a, big_b, "a", "b", 2, 50);
	CHECK(capped.find("more lines") != std::string::npos);
}

void test_messages() {
	const std::string before = "# P\n## Steps\n- a\n- b\n";
	const std::string after = "# P\n## Steps\n- a\n- b2\n- c\n";
	const std::string m = edit_message("v3", before, after, "e-1");
	CHECK(m.starts_with("[Plan Review] The user edited the plan (v3 \xE2\x86\x92 v3+edits):"));
	CHECK(m.find("```diff\n--- plan v3\n") != std::string::npos);
	CHECK(m.find("-- b\n+- b2\n+- c\n") != std::string::npos);
	CHECK(m.find("Acknowledge the changes") != std::string::npos);
	CHECK(message_ref(m) == "e-1");
	CHECK(is_review_message(m));
	// from an edited label: "v3+edits -> v3+edits"
	CHECK(edit_message("v3+edits", before, after, "e-2").find("(v3+edits \xE2\x86\x92 v3+edits)") != std::string::npos);
	Ask ask;
	ask.version = 2;
	ask.section = "Steps";
	ask.quote = "- a";
	ask.question = "Why a first?";
	ask.ref = "q-7";
	const std::string q = question_message(ask);
	CHECK(q.find("(v2), section \"Steps\":\n> - a\n") != std::string::npos);
	CHECK(q.find("Why a first?") != std::string::npos);
	CHECK(message_ref(q) == "q-7");
	const std::string g = grill_message(4, { "Rollout", "Steps" }, "g-1");
	CHECK(g.find("- [assumption|unverified|risk|missing|alternative|question] (Section:") != std::string::npos);
	CHECK(g.find("\"Rollout\", \"Steps\"") != std::string::npos);
	CHECK(apply_message(1, "Steps", "do c first", "/p/plan.md", "a-1").find("Update the plan file /p/plan.md") != std::string::npos);
	CHECK(message_ref("no ref") == "");
}

void test_grill_parse() {
	const std::string answer = "Here is my critique:\n"
							   "- [assumption] (Section: Context) The lexer is not involved.\n"
							   "- [Unverified claim] (Section: \"Steps\") parse_expr is the only caller\n"
							   "  of the tokenizer.\n"
							   "2. **[risk]** (section: Rollout) - The flag may leak.\n"
							   "- [missing step] Add a regression test.\n"
							   "Some trailing prose.\n";
	const auto items = parse_grill(answer);
	CHECK(items.size() == 4);
	CHECK(items[0].kind == "assumption" && items[0].section == "Context" && items[0].text == "The lexer is not involved.");
	CHECK(items[1].kind == "unverified" && items[1].section == "Steps" && items[1].text == "parse_expr is the only caller of the tokenizer.");
	CHECK(items[2].kind == "risk" && items[2].section == "Rollout" && items[2].text == "The flag may leak.");
	CHECK(items[3].kind == "missing" && items[3].section.empty());
	CHECK(grill_kind_label("missing") == "Missing step");
}

std::vector<Step> steps() {
	std::vector<Step> s;
	auto tool = [&](std::string name, std::string input, std::string result = {}, std::string agent = {}) {
		Step st;
		st.kind = Step::Kind::Tool;
		st.tool = std::move(name);
		st.input_json = std::move(input);
		st.result = std::move(result);
		st.agent = std::move(agent);
		st.block = static_cast<int>(s.size());
		s.push_back(st);
	};
	Step u;
	u.kind = Step::Kind::User;
	u.text = "Plan the parser fix";
	s.push_back(u);
	tool("Read", R"({"file_path":"/repo/src/parser.c"})");
	tool("Grep", R"({"pattern":"parse_expr","path":"/repo/src"})", "src/parser.c:40");
	tool("Bash", R"({"command":"git log -3 --oneline"})", "abc fix");
	tool("AskUserQuestion", R"({"questions":[{"question":"Keep the old API?"}]})", "Keep the old API?: yes");
	tool("Task", R"({"description":"Review the plan","subagent_type":"plan-reviewer"})", "Looks fine");
	tool("TodoWrite", R"({"todos":[]})");
	tool("ExitPlanMode", R"({"plan":"# x"})");
	Step review;
	review.kind = Step::Kind::User;
	review.text = "[Plan Review] A question";
	s.push_back(review);
	return s;
}

void test_trail_evidence() {
	const auto trail = build_trail(steps(), "/repo");
	CHECK(trail.size() == 7); // the user, read, search, command, question, review, plan (no TodoWrite, no review message)
	CHECK(trail[0].kind == TrailItem::Kind::User);
	CHECK(trail[1].kind == TrailItem::Kind::Read && trail[1].title == "Read src/parser.c" && trail[1].path == "/repo/src/parser.c");
	CHECK(trail[2].kind == TrailItem::Kind::Search && trail[2].pattern == "parse_expr" && trail[2].title == "Search \"parse_expr\" in src");
	CHECK(trail[3].kind == TrailItem::Kind::Command && trail[3].title == "git log -3 --oneline");
	CHECK(trail[4].kind == TrailItem::Kind::Question && trail[4].detail == "Keep the old API?: yes");
	CHECK(trail[5].kind == TrailItem::Kind::Review);
	CHECK(trail[6].kind == TrailItem::Kind::Plan && trail[6].title == "Proposed the plan (v1)");
	const auto files = trail_files(trail);
	CHECK(files.size() == 2 && files[0] == "/repo/src/parser.c" && files[1] == "/repo/src");

	const auto m = mentioned_paths("See `src/parser.c:42`, src/lexer.h and tests/test_parser.py; not https://x.io/a.md, e.g this, v1.2, src/plan");
	CHECK(m.size() == 4);
	CHECK(m[0] == "src/parser.c");
	CHECK(m[1] == "src/lexer.h");
	CHECK(m[2] == "tests/test_parser.py");
	CHECK(m[3] == "src/plan");
	CHECK(mention_matches("src/parser.c", "/repo/src/parser.c", "/repo"));
	CHECK(mention_matches("parser.c", "/repo/src/parser.c", "/repo"));
	CHECK(!mention_matches("arser.c", "/repo/src/parser.c", "/repo"));
	CHECK(!mention_matches("src/lexer.h", "/repo/src/parser.c", "/repo"));

	const auto sections = parse_sections(kPlan);
	const auto ev = link_evidence(sections, trail, "/repo");
	CHECK(ev.size() == 4);
	CHECK(!ev[0].found());                           // the title: names nothing
	CHECK(ev[1].found() && ev[1].files.size() == 1); // Context: parser.c read
	CHECK(ev[1].unread.size() == 1 && ev[1].unread[0] == "src/lexer.h");
	CHECK(ev[2].found() && ev[2].searches.size() == 1 && ev[2].searches[0] == "parse_expr"); // Steps: searched
	CHECK(ev[2].unread.size() == 1);
	CHECK(!ev[3].found()); // Rollout: no evidence (the URL is no file)
}

void test_sources() {
	CHECK(is_plan_path("/p/docs/planos/plano-auth.md"));
	CHECK(is_plan_path("/p/PLAN.md"));
	CHECK(is_plan_path("/p/docs/migration-plan.md"));
	CHECK(is_plan_path("plans/x.md"));
	CHECK(is_plan_path("C:\\p\\plans\\x.md"));
	CHECK(!is_plan_path("/p/README.md"));
	CHECK(!is_plan_path("/p/plans/x.txt"));
	CHECK(!is_plan_path("/p/explanation.md"));
	const Json todos = *Json::parse(R"([{"content":"Fix hello.go","status":"in_progress"},{"content":"Run the tests","status":"completed"}])");
	const std::string md = todos_markdown(todos);
	CHECK(md == "# Plan\n\n- [ ] Fix hello.go *(in progress)*\n- [x] Run the tests\n");
	const Json todos2 = *Json::parse(R"([{"content":"Fix hello.go","status":"completed"},{"content":"Run the tests","status":"completed"}])");
	CHECK(todos_identity(todos) == todos_identity(todos2));
}

void test_model() {
	Plan p;
	p.id = "s1";
	p.session_key = "s1";
	CHECK(p.add_version("# A\nx\n", "planner", 10, "tool-1"));
	CHECK(p.latest() == 1 && p.known_label == "v1" && p.title == "A");
	CHECK(!p.add_version("# A\nx", "planner", 11, "tool-2"));   // the same text again
	CHECK(!p.add_version("# A\ny\n", "planner", 12, "tool-1")); // the same call
	CHECK(p.add_version("# A\ny\n", "planner", 13, "tool-3"));
	CHECK(p.latest() == 2 && p.version(1) && p.version(1)->text == "# A\nx\n");
	CHECK(!p.edited("# A\ny"));
	CHECK(p.edited("# A\nz\n"));
	p.told("# A\nz\n");
	CHECK(p.known_label == "v2+edits" && !p.edited("# A\nz\n"));
	CHECK(p.state() == State::Draft);
	Thread& t = p.new_thread("Steps", "- a", "", 2);
	t.waiting = true;
	t.messages.push_back({ "you", "why?", 14 });
	CHECK(p.state() == State::Waiting);
	t.waiting = false;
	p.unseen = true;
	CHECK(p.state() == State::Updated);
	p.unseen = false;
	p.approved = true;
	CHECK(p.state() == State::Approved);
	CHECK(std::string(state_label(State::Waiting)) == "Waiting for planner");
	Plan back = Plan::from_json(*Json::parse(p.to_json().dump()));
	CHECK(back.versions.size() == 2 && back.versions[1].tool_id == "tool-3");
	CHECK(back.threads.size() == 1 && back.threads[0].messages[0].text == "why?" && back.threads[0].section == "Steps");
	CHECK(back.known_label == "v2+edits" && back.approved && back.notify && back.thread_seq == 1);
	CHECK(back.thread("t1") != nullptr);
}

} // namespace

int main() {
	test_sections();
	test_diff();
	test_messages();
	test_grill_parse();
	test_trail_evidence();
	test_sources();
	test_model();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
