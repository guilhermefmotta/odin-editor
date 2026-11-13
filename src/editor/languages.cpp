#include "editor/languages.hpp"

#include <Raven.h>

#include <initializer_list>

namespace ed {

namespace {

RLanguageDesc odin() {
	RLanguageDesc d{};
	d.name = "Odin";
	d.extensions = "odin";
	d.keywords =
		"package import proc struct enum union map bit_set bit_field if else when for in not_in return defer "
		"switch case do break continue fallthrough using distinct dynamic auto_cast cast transmute or_return "
		"or_else or_break or_continue where context foreign matrix";
	d.types =
		"int uint i8 i16 i32 i64 i128 u8 u16 u32 u64 u128 f16 f32 f64 bool b8 b16 b32 b64 string cstring "
		"rune byte uintptr rawptr typeid any complex64 complex128 quaternion256 "
		"i16le i32le i64le u16le u32le u64le i16be i32be i64be u16be u32be u64be "
		"len cap make new free delete append pop copy clear reserve resize min max abs clamp assert panic "
		"size_of align_of offset_of type_of print println printf unimplemented unreachable inject_at "
		"ordered_remove unordered_remove";
	d.constants = "nil true false";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"'";
	d.multiline_strings = "`";
	d.directive = "#";
	d.annotation = "@";
	d.flags = R_LANGUAGE_NESTED_COMMENTS | R_LANGUAGE_CHAR_LITERALS;
	return d;
}

RLanguageDesc go() {
	RLanguageDesc d{};
	d.name = "Go";
	d.extensions = "go";
	d.keywords =
		"break case chan const continue default defer else fallthrough for func go goto if import interface "
		"map package range return select struct switch type var";
	d.types =
		"bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 "
		"uint16 uint32 uint64 uintptr any append cap close complex copy delete imag len make new panic print "
		"println real recover";
	d.constants = "true false nil iota";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"'";
	d.multiline_strings = "`";
	d.flags = R_LANGUAGE_CHAR_LITERALS;
	return d;
}

RLanguageDesc toml() {
	RLanguageDesc d{};
	d.name = "TOML";
	d.extensions = "toml";
	d.constants = "true false inf nan";
	d.line_comment = "#";
	d.string_quotes = "\"'";
	d.multiline_strings = "\"\"\" '''";
	return d;
}

RLanguageDesc lua() {
	RLanguageDesc d{};
	d.name = "Lua";
	d.extensions = "lua";
	d.keywords = "and break do else elseif end for function goto if in local not or repeat return then until while";
	d.types = "print pairs ipairs require type tostring tonumber setmetatable getmetatable error pcall select table string math";
	d.constants = "nil true false";
	d.line_comment = "--";
	d.block_comment_start = "--[[";
	d.block_comment_end = "]]";
	d.string_quotes = "\"'";
	d.multiline_strings = "[[...]]";
	return d;
}

RLanguageDesc shell() {
	RLanguageDesc d{};
	d.name = "Shell";
	d.extensions = "sh;bash;zsh";
	d.keywords = "if then else elif fi for while until do done case esac in function return local export select time";
	d.types = "echo printf cd ls set unset shift exit source read test eval exec trap";
	d.constants = "true false";
	d.line_comment = "#";
	d.string_quotes = "\"'";
	return d;
}

RLanguageDesc yaml() {
	RLanguageDesc d{};
	d.name = "YAML";
	d.extensions = "yml;yaml";
	d.constants = "true false null yes no on off";
	d.line_comment = "#";
	d.string_quotes = "\"'";
	return d;
}

RLanguageDesc batch() {
	RLanguageDesc d{};
	d.name = "Batch";
	d.extensions = "bat;cmd";
	d.keywords = "if else for in do goto call exit set echo rem not exist defined errorlevel setlocal endlocal";
	d.line_comment = "::";
	d.string_quotes = "\"";
	d.flags = R_LANGUAGE_IGNORE_CASE;
	return d;
}

} // namespace

void register_languages() {
	static bool done = false;
	if (done) return;
	done = true;
	for (const RLanguageDesc& d : { odin(), go(), toml(), lua(), shell(), yaml(), batch() }) {
		RLanguageDesc existing{};
		if (!Rlanguage_get(d.name, &existing)) Rlanguage_register(&d);
	}
}

} // namespace ed
