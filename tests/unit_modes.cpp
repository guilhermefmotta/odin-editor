// The Lean and Terse modes (modes/modes): the text of each level, Off left out, the order a session's
// level is resolved in (session > bot > [ai]), the context each engine family gets with them, and
// where they are kept (a bot's front matter, a session's record, [ai] lean / terse).
#include "core/config.hpp"
#include "modes/modes.hpp"
#include "session/session_model.hpp"
#include "team/teammate.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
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

using namespace ed::modes;

bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

constexpr Level kLevels[] = { Level::Lite, Level::Full, Level::Ultra };

void test_levels() {
	for (const Level l : { Level::Off, Level::Lite, Level::Full, Level::Ultra }) CHECK(parse_level(level_key(l)) == l);
	CHECK(parse_level(" Full ") == Level::Full);
	CHECK(parse_level("ULTRA") == Level::Ultra);
	CHECK(!parse_level(""));
	CHECK(!parse_level("max"));
	CHECK(level_label(Level::Lite) == "Lite" && mode_name(Mode::Terse) == "Terse");
}

void test_text() {
	// Off: nothing at all
	CHECK(mode_text(Mode::Lean, Level::Off).empty());
	CHECK(mode_text(Mode::Terse, Level::Off).empty());
	for (const Level l : kLevels) {
		const std::string lean = mode_text(Mode::Lean, l), terse = mode_text(Mode::Terse, l);
		CHECK(has(lean, "Lean (" + std::string(level_key(l)) + ")"));
		CHECK(has(terse, "Terse (" + std::string(level_key(l)) + ")"));
		// Lean always ends with what was skipped
		CHECK(has(lean, "skipped"));
		// Terse keeps code, commands, errors and terms exact, every negation, the user's language, and the
		// text that outlives the chat in normal prose, at every level
		CHECK(has(terse, "code, commands"));
		CHECK(has(terse, "error messages"));
		CHECK(has(terse, "technical terms"));
		CHECK(has(terse, "Never drop a negation"));
		CHECK(has(terse, "language the user writes in"));
		CHECK(has(terse, "commit messages") && has(terse, "code comments") && has(terse, "documentation") && has(terse, "pull request"));
		CHECK(has(terse, "normal, complete prose"));
	}
	// each level says something of its own
	CHECK(mode_text(Mode::Lean, Level::Lite) != mode_text(Mode::Lean, Level::Full));
	CHECK(mode_text(Mode::Lean, Level::Full) != mode_text(Mode::Lean, Level::Ultra));
	CHECK(has(mode_text(Mode::Lean, Level::Lite), "name it in one line"));
	CHECK(has(mode_text(Mode::Lean, Level::Full), "No speculative code"));
	CHECK(has(mode_text(Mode::Lean, Level::Full), "reuse what this codebase already"));
	CHECK(!has(mode_text(Mode::Lean, Level::Full), "Question the request"));
	CHECK(has(mode_text(Mode::Lean, Level::Ultra), "Question the request"));
	CHECK(has(mode_text(Mode::Lean, Level::Ultra), "No speculative code")); // ultra is full and more
	CHECK(has(mode_text(Mode::Terse, Level::Lite), "Full sentences"));
	CHECK(has(mode_text(Mode::Terse, Level::Full), "fragments are fine"));
	CHECK(has(mode_text(Mode::Terse, Level::Ultra), "one word where one word does"));
	CHECK(has(mode_text(Mode::Terse, Level::Ultra), "invent abbreviations"));
}

void test_instructions() {
	CHECK(instructions({}).empty());
	ModeSettings lean{ Level::Full, Level::Off };
	const std::string a = instructions(lean);
	CHECK(has(a, "<odin-modes>") && has(a, "</odin-modes>"));
	CHECK(has(a, "Lean (full)"));
	CHECK(!has(a, "Terse ("));
	const std::string both = instructions({ Level::Lite, Level::Ultra });
	CHECK(has(both, "Lean (lite)") && has(both, "Terse (ultra)"));
	CHECK(both.find("Lean (") < both.find("Terse ("));
	// a change after the engine got them: the new block, or that both are off now
	CHECK(has(changed_note(a), a) && has(changed_note(a), "replace"));
	CHECK(has(changed_note({}), "off") && !has(changed_note({}), "<odin-modes>"));
}

void test_resolve() {
	// nothing set: Off
	CHECK(resolve({}, {}, {}) == ModeSettings{});
	// [ai] alone
	CHECK(resolve({}, {}, { "full", "lite" }) == (ModeSettings{ Level::Full, Level::Lite }));
	// the bot over [ai]
	CHECK(resolve({}, { "ultra", "" }, { "full", "lite" }) == (ModeSettings{ Level::Ultra, Level::Lite }));
	// the session over both, Off included (a session turns a mode off that its bot has on)
	CHECK(resolve({ "off", "" }, { "ultra", "full" }, { "full", "lite" }) == (ModeSettings{ Level::Off, Level::Full }));
	CHECK(resolve({ "", "ultra" }, { "lite", "" }, { "", "" }) == (ModeSettings{ Level::Lite, Level::Ultra }));
	// an unknown word is not a choice: the next layer decides
	CHECK(resolve({ "max", "?" }, { "lite", "" }, { "full", "full" }) == (ModeSettings{ Level::Lite, Level::Full }));
}

void test_engine_context() {
	const std::string map = "Workspace map:\n- /w/api";
	const std::string on = instructions({ Level::Full, Level::Full });
	// Claude Code: its system prompt (--append-system-prompt), nothing before the first message
	{
		const EngineContext c = engine_context(Family::Claude, map, on);
		CHECK(c.first_message.empty());
		CHECK(has(c.system_prompt, map) && has(c.system_prompt, "Lean (full)") && has(c.system_prompt, "Terse (full)"));
		CHECK(c.system_prompt.find(map) < c.system_prompt.find("<odin-modes>"));
		// the modes alone (no search scope, no map)
		const EngineContext alone = engine_context(Family::Claude, "", on);
		CHECK(alone.system_prompt == on);
		// Off: absent (the map stays as it was)
		CHECK(engine_context(Family::Claude, map, instructions({})).system_prompt == map);
		CHECK(engine_context(Family::Claude, "", instructions({})).system_prompt.empty());
	}
	// an ACP agent (Codex, Antigravity, Kiro, OpenCode): an <instructions> block before its first message
	{
		const EngineContext c = engine_context(Family::Acp, map, on);
		CHECK(c.system_prompt.empty());
		CHECK(c.first_message.starts_with("<instructions>\n") && has(c.first_message, "</instructions>"));
		CHECK(has(c.first_message, map) && has(c.first_message, "Lean (full)") && has(c.first_message, "Terse (full)"));
		CHECK(engine_context(Family::Acp, "", on).first_message == "<instructions>\n" + on + "\n</instructions>\n\n");
		const EngineContext off = engine_context(Family::Acp, map, instructions({}));
		CHECK(has(off.first_message, map) && !has(off.first_message, "odin-modes"));
		CHECK(engine_context(Family::Acp, "", instructions({})).first_message.empty());
	}
	// every level reaches both families; Off never does
	for (const Family f : { Family::Claude, Family::Acp })
		for (const Mode m : { Mode::Lean, Mode::Terse })
			for (const Level l : { Level::Off, Level::Lite, Level::Full, Level::Ultra }) {
				ModeSettings s;
				(m == Mode::Lean ? s.lean : s.terse) = l;
				const EngineContext c = engine_context(f, "", instructions(s));
				const std::string all = c.system_prompt + c.first_message;
				const std::string mark = std::string(mode_name(m)) + " (" + std::string(level_key(l)) + ")";
				if (l == Level::Off) CHECK(all.empty());
				else CHECK(has(all, mark) && has(all, mode_text(m, l)));
			}
}

void test_teammate() {
	const auto t = ed::team::parse_markdown("---\nname: revi\nlean: Full\nterse: \"ultra\"\n---\n\nReview.\n");
	CHECK(t && t->lean == "full" && t->terse == "ultra");
	const auto bad = ed::team::parse_markdown("---\nname: revi\nlean: max\n---\n\nReview.\n");
	CHECK(bad && bad->lean.empty() && bad->terse.empty());
	// written back with the editor's keys (a plain Claude Code agent file leaves them out)
	ed::team::Teammate m;
	m.id = "impl";
	m.name = "Impl";
	m.lean = "lite";
	const std::string md = ed::team::to_markdown(m);
	CHECK(has(md, "lean: lite\n") && !has(md, "terse:"));
	const auto again = ed::team::parse_markdown(md);
	CHECK(again && again->lean == "lite" && again->terse.empty());
	CHECK(!has(ed::team::to_markdown(m, false), "lean:"));
}

void test_record(const std::filesystem::path& dir) {
	ed::session::SessionRecord r;
	r.key = "100-1";
	r.repo = "/w";
	r.title = "a session";
	r.terse = "full";
	ed::session::SessionRecord plain;
	plain.key = "100-2";
	plain.repo = "/w";
	plain.title = "another";
	const std::string block = ed::session::record_block(r);
	CHECK(has(block, "modes\t\tfull\n"));
	CHECK(!has(ed::session::record_block(plain), "modes\t")); // nothing set: no line
	const std::filesystem::path file = dir / "sessions.tsv";
	ed::session::save_records(file, { r, plain });
	const auto loaded = ed::session::load_records(file);
	CHECK(loaded.size() == 2);
	if (loaded.size() == 2) {
		CHECK(loaded[0].lean.empty() && loaded[0].terse == "full");
		CHECK(loaded[1].lean.empty() && loaded[1].terse.empty());
	}
}

void test_config(const std::filesystem::path& dir) {
	const std::filesystem::path file = dir / "config.toml";
	{
		std::ofstream out(file);
		out << "[ai]\nlean = \"ultra\"\nterse = \"lite\"\n";
	}
	ed::Config c;
	CHECK(c.ai_lean == "off" && c.ai_terse == "off"); // the default
	c.load_file(file);
	CHECK(c.ai_lean == "ultra" && c.ai_terse == "lite");
	{
		std::ofstream out(file);
		out << "[ai]\nlean = \"loud\"\n";
	}
	ed::Config d;
	d.load_file(file);
	CHECK(d.ai_lean == "off"); // an unknown level is ignored
}

} // namespace

int main() {
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "odin-unit-modes";
	std::error_code error;
	std::filesystem::remove_all(dir, error);
	std::filesystem::create_directories(dir, error);
	test_levels();
	test_text();
	test_instructions();
	test_resolve();
	test_engine_context();
	test_teammate();
	test_record(dir);
	test_config(dir);
	std::filesystem::remove_all(dir, error);
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
