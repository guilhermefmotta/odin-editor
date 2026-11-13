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

RLanguageDesc dart() {
	RLanguageDesc d{};
	d.name = "Dart";
	d.extensions = "dart";
	d.keywords =
		"abstract as assert async await base break case catch class const continue covariant default deferred do "
		"dynamic else enum export extends extension external factory final finally for Function get hide if implements "
		"import in interface is late library mixin new on operator part required rethrow return sealed set show static "
		"super switch sync this throw try typedef var void when while with yield";
	d.types =
		"int double num bool String List Map Set Iterable Future Stream Object Never Null Record Type Symbol "
		"Duration DateTime Uri RegExp StringBuffer Completer Widget BuildContext State StatelessWidget StatefulWidget "
		"print";
	d.constants = "true false null";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"'";
	d.multiline_strings = "\"\"\" '''";
	d.annotation = "@";
	d.flags = R_LANGUAGE_NESTED_COMMENTS;
	return d;
}

RLanguageDesc kotlin() {
	RLanguageDesc d{};
	d.name = "Kotlin";
	d.extensions = "kt;kts";
	d.keywords =
		"as break class continue do else for fun if in interface is object package return super this throw try "
		"typealias typeof val var when while by catch constructor delegate dynamic field file finally get import init "
		"param property receiver set setparam where actual abstract annotation companion const crossinline data enum "
		"expect external final infix inline inner internal lateinit noinline open operator out override private "
		"protected public reified sealed suspend tailrec vararg value";
	d.types = "Int Long Short Byte Double Float Boolean Char String Unit Any Nothing Array List MutableList Map "
		"MutableMap Set MutableSet Pair Triple println print listOf mapOf setOf mutableListOf mutableMapOf";
	d.constants = "true false null";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"'";
	d.multiline_strings = "\"\"\"";
	d.annotation = "@";
	d.flags = R_LANGUAGE_NESTED_COMMENTS | R_LANGUAGE_CHAR_LITERALS;
	return d;
}

RLanguageDesc swift() {
	RLanguageDesc d{};
	d.name = "Swift";
	d.extensions = "swift";
	d.keywords =
		"associatedtype class deinit enum extension fileprivate func import init inout internal let open operator "
		"private precedencegroup protocol public rethrows static struct subscript typealias var break case catch "
		"continue default defer do else fallthrough for guard if in repeat return throw switch where while as is "
		"try throws async await actor some any self Self super mutating nonmutating override final lazy weak unowned "
		"convenience required optional indirect";
	d.types = "Int Int8 Int16 Int32 Int64 UInt Double Float Bool String Character Array Dictionary Set Optional "
		"Result Error Void Never AnyObject print";
	d.constants = "true false nil";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"";
	d.multiline_strings = "\"\"\"";
	d.directive = "#";
	d.annotation = "@";
	d.flags = R_LANGUAGE_NESTED_COMMENTS;
	return d;
}

RLanguageDesc php() {
	RLanguageDesc d{};
	d.name = "PHP";
	d.extensions = "php;phtml";
	d.keywords =
		"abstract and as break callable case catch class clone const continue declare default do echo else elseif "
		"empty enddeclare endfor endforeach endif endswitch endwhile enum extends final finally fn for foreach function "
		"global goto if implements include include_once instanceof insteadof interface isset list match namespace new "
		"or print private protected public readonly require require_once return static switch throw trait try unset use "
		"var while xor yield";
	d.types = "int float bool string array object mixed void iterable self parent";
	d.constants = "true false null";
	d.line_comment = "//";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "\"'";
	d.annotation = "#[";
	d.flags = R_LANGUAGE_IGNORE_CASE;
	return d;
}

RLanguageDesc ruby() {
	RLanguageDesc d{};
	d.name = "Ruby";
	d.extensions = "rb;rake;gemspec";
	d.keywords =
		"alias and begin break case class def defined? do else elsif end ensure for if in module next not or redo "
		"rescue retry return self super then undef unless until when while yield require require_relative include "
		"extend attr_accessor attr_reader attr_writer private protected public lambda proc puts";
	d.types = "Integer Float String Array Hash Symbol Proc Object Class Module Struct";
	d.constants = "true false nil";
	d.line_comment = "#";
	d.string_quotes = "\"'";
	return d;
}

RLanguageDesc sql() {
	RLanguageDesc d{};
	d.name = "SQL";
	d.extensions = "sql";
	d.keywords =
		"select from where insert into values update set delete create table drop alter add column index view join "
		"inner left right outer full on as and or not null is in exists between like group by order having limit "
		"offset union all distinct primary key foreign references default unique check constraint begin commit "
		"rollback transaction case when then else end returning with recursive";
	d.types = "int integer bigint smallint text varchar char boolean bool date timestamp real float numeric decimal "
		"serial uuid json jsonb blob";
	d.constants = "true false";
	d.line_comment = "--";
	d.block_comment_start = "/*";
	d.block_comment_end = "*/";
	d.string_quotes = "'";
	d.flags = R_LANGUAGE_IGNORE_CASE;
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
	for (const RLanguageDesc& d : { odin(), go(), dart(), kotlin(), swift(), php(), ruby(), sql(), toml(), lua(), shell(), yaml(), batch() }) {
		RLanguageDesc existing{};
		if (!Rlanguage_get(d.name, &existing)) Rlanguage_register(&d);
	}
}

} // namespace ed
