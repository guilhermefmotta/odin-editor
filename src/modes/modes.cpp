#include "modes/modes.hpp"

#include <cctype>

namespace ed::modes {

std::string_view level_key(Level level) {
	switch (level) {
	case Level::Lite: return "lite";
	case Level::Full: return "full";
	case Level::Ultra: return "ultra";
	case Level::Off: break;
	}
	return "off";
}

std::optional<Level> parse_level(std::string_view text) {
	std::string word;
	for (const char c : text)
		if (!std::isspace(static_cast<unsigned char>(c))) word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (word == "off") return Level::Off;
	if (word == "lite") return Level::Lite;
	if (word == "full") return Level::Full;
	if (word == "ultra") return Level::Ultra;
	return std::nullopt;
}

std::string_view mode_name(Mode mode) { return mode == Mode::Lean ? "Lean" : "Terse"; }

std::string_view level_label(Level level) {
	switch (level) {
	case Level::Lite: return "Lite";
	case Level::Full: return "Full";
	case Level::Ultra: return "Ultra";
	case Level::Off: break;
	}
	return "Off";
}

namespace {

// Lean: the smallest change that solves the whole task (after ponytail, MIT)
constexpr std::string_view kLeanCore =
	"Solve the whole task with as little new code as the task allows.\n"
	"- Read the code the task touches first. Find every place the change has to reach (callers, tests, fixtures, "
	"config, exports): that is the scope. Features nobody asked for are not.\n"
	"- Take the first of these that works: leave it out (and say so in one line); reuse what this codebase already "
	"has, the way it already uses it; the standard library or the platform; a dependency already installed; only "
	"then new code, the least that works. Never add a dependency for a few lines.\n"
	"- No speculative code: no options, settings, abstractions, wrappers or \"for later\" paths nobody asked for. "
	"Keep the structure and conventions the code has. Deleting beats adding.\n"
	"- Economical, not careless: fix a bug's root cause once, where it lives, and update every caller, test and "
	"fixture the change breaks. Code you move keeps its validation and error handling. New non-trivial logic gets "
	"one small test.\n"
	"- Never cut validation at trust boundaries, error handling that prevents data loss, security, accessibility, "
	"or anything the user asked for.\n"
	"- Comment only the reason the code cannot show. A known shortcut gets a one-line comment with its limit.\n"
	"- End your reply with one or two lines: what you skipped or did not verify, and any risk the user should know.";

// Terse: short replies, the technical substance whole (after caveman's skills, MIT)
constexpr std::string_view kTerseKeep =
	"- Keep exact: code, commands, paths, identifiers, API names, error messages, numbers and units, technical terms. "
	"Code blocks stay as they are.\n"
	"- Never drop a negation or a limit (not, never, no, only, except, unless): the meaning must not change.\n"
	"- Reply in the language the user writes in; shorten the style, never switch the language.\n"
	"- Text that outlives this chat is written in normal, complete prose: commit messages, code comments, "
	"documentation, pull request, merge request and issue text, messages to other people.\n"
	"- Write plainly and in full where brevity could mislead: security warnings, confirming an irreversible action, "
	"steps whose order matters, or when the user asks you to clarify.";

std::string lean_text(Level level) {
	std::string out = "Lean (" + std::string(level_key(level)) + "): ";
	if (level == Level::Lite) {
		return out + "build what was asked, completely. When a clearly smaller option would also do the job (less code, "
					 "no new dependency, reusing what exists), name it in one line so the user can choose. End with one line on what you skipped or did not verify.";
	}
	out += std::string(kLeanCore);
	if (level == Level::Ultra) {
		out += "\n- Question the request too: before building, push back on any part the need does not justify and "
			   "propose the smaller version. Build what is left once the user agrees, or when the need is clear.";
	}
	return out;
}

std::string terse_text(Level level) {
	std::string out = "Terse (" + std::string(level_key(level)) + "): short replies, the whole technical substance kept.\n";
	if (level == Level::Lite) {
		out += "- No filler, pleasantries, hedging or restating the question. Full sentences, professional and tight.\n";
	} else if (level == Level::Full) {
		out += "- Short sentences; fragments are fine. Drop articles, filler and pleasantries. Plain short words.\n"
			   "- No narration before or between tool calls, no decorative tables or emoji. From a long log, quote only "
			   "the line that decides.\n";
	} else {
		out += "- As short as stays unambiguous: one word where one word does, each fact once, fragments and lists over "
			   "prose. No narration of tool calls, no decoration.\n"
			   "- Do not invent abbreviations or use arrows for words: they save nothing and cost clarity.\n";
	}
	return out + std::string(kTerseKeep);
}

} // namespace

std::string mode_text(Mode mode, Level level) {
	if (level == Level::Off) return {};
	return mode == Mode::Lean ? lean_text(level) : terse_text(level);
}

ModeSettings resolve(ModeChoice session, ModeChoice bot, ModeChoice config) {
	auto pick = [](std::string_view a, std::string_view b, std::string_view c) {
		for (const std::string_view v : { a, b, c })
			if (const auto l = parse_level(v)) return *l;
		return Level::Off;
	};
	ModeSettings m;
	m.lean = pick(session.lean, bot.lean, config.lean);
	m.terse = pick(session.terse, bot.terse, config.terse);
	return m;
}

std::string instructions(const ModeSettings& settings) {
	if (!settings.any()) return {};
	std::string out = "<odin-modes>\nThe user turned these modes on for this session in Odin. Follow them in every reply "
					  "until Odin says they changed. A subagent you hand work to with your own tools (Task, Agent) does not "
					  "see them: include them in its prompt (bots started with Odin's delegate tool get their modes from Odin).\n";
	for (const Mode m : { Mode::Lean, Mode::Terse })
		if (const std::string text = mode_text(m, settings.of(m)); !text.empty()) out += "\n" + text + "\n";
	return out + "</odin-modes>";
}

std::string changed_note(std::string_view modes) {
	if (modes.empty())
		return "<odin-context>\nThe user turned the Lean and Terse modes off for this session: ignore the modes given "
			   "earlier and work and reply as you normally do.\n</odin-context>\n\n";
	return "<odin-context>\nThe user changed this session's modes. These replace the modes given earlier:\n" + std::string(modes) +
		"\n</odin-context>\n\n";
}

EngineContext engine_context(Family family, std::string_view base, std::string_view modes) {
	std::string all(base);
	if (!modes.empty()) all += (all.empty() ? "" : "\n\n") + std::string(modes);
	EngineContext c;
	if (all.empty()) return c;
	if (family == Family::Claude) c.system_prompt = std::move(all);
	else c.first_message = "<instructions>\n" + all + "\n</instructions>\n\n";
	return c;
}

} // namespace ed::modes
