# Tree-sitter (MIT) and the grammars of the languages Odin's code graph reads (src/graph/, the
# native port of graphify: docs/plans/native-intelligence.md, N1). Plain C, compiled in: no runtime,
# no Python, nothing to install. Each one pinned to a release tarball and its hash (like libgit2).
# Defines `odin_tree_sitter` (the library, the grammars and tree_sitter/api.h).
include(FetchContent)
# FetchContent_Populate on a declared name (CMake >= 3.30 warns otherwise)
if(POLICY CMP0169)
	cmake_policy(SET CMP0169 OLD)
endif()

set(_ts_core_version 0.25.10)
FetchContent_Declare(tree_sitter_core
	URL https://github.com/tree-sitter/tree-sitter/archive/refs/tags/v${_ts_core_version}.tar.gz
	URL_HASH SHA256=ad5040537537012b16ef6e1210a572b927c7cdc2b99d1ee88d44a7dcdc3ff44c
	DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_GetProperties(tree_sitter_core)
if(NOT tree_sitter_core_POPULATED)
	FetchContent_Populate(tree_sitter_core)
endif()

add_library(odin_tree_sitter STATIC ${tree_sitter_core_SOURCE_DIR}/lib/src/lib.c)
target_include_directories(odin_tree_sitter
	PRIVATE ${tree_sitter_core_SOURCE_DIR}/lib/src ${tree_sitter_core_SOURCE_DIR}/lib/src/wasm
	PUBLIC ${tree_sitter_core_SOURCE_DIR}/lib/include)
set_target_properties(odin_tree_sitter PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
if(MSVC)
	target_compile_options(odin_tree_sitter PRIVATE /W0)
else()
	target_compile_options(odin_tree_sitter PRIVATE -w)
	target_compile_definitions(odin_tree_sitter PRIVATE _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE)
endif()

# odin_ts_grammar(<name> <repo> <tag> <sha256> <src-subdir...>): one static library per grammar
# (each has its own tree_sitter/parser.h), linked into odin_tree_sitter
function(odin_ts_grammar name repo tag sha)
	FetchContent_Declare(ts_${name}
		URL https://github.com/${repo}/archive/refs/tags/${tag}.tar.gz
		URL_HASH SHA256=${sha}
		DOWNLOAD_EXTRACT_TIMESTAMP ON)
	FetchContent_GetProperties(ts_${name})
	if(NOT ts_${name}_POPULATED)
		FetchContent_Populate(ts_${name})
	endif()
	set(dir ${ts_${name}_SOURCE_DIR})
	foreach(sub IN LISTS ARGN)
		string(REPLACE "/" "_" suffix "${sub}")
		set(target odin_ts_${name}${suffix})
		set(srcs ${dir}/${sub}/src/parser.c)
		if(EXISTS ${dir}/${sub}/src/scanner.c)
			list(APPEND srcs ${dir}/${sub}/src/scanner.c)
		endif()
		add_library(${target} STATIC ${srcs})
		target_include_directories(${target} PRIVATE ${dir}/${sub}/src)
		set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
		if(MSVC)
			target_compile_options(${target} PRIVATE /W0 /utf-8)
		else()
			target_compile_options(${target} PRIVATE -w -O2)
		endif()
		target_link_libraries(odin_tree_sitter PUBLIC ${target})
	endforeach()
endfunction()

odin_ts_grammar(python tree-sitter/tree-sitter-python v0.25.0
	4609a3665a620e117acf795ff01b9e965880f81745f287a16336f4ca86cf270c .)
odin_ts_grammar(javascript tree-sitter/tree-sitter-javascript v0.25.0
	9712fc283d3dc01d996d20b6392143445d05867a7aad76fdd723824468428b86 .)
odin_ts_grammar(typescript tree-sitter/tree-sitter-typescript v0.23.2
	2c4ce711ae8d1218a3b2f899189298159d672870b5b34dff5d937bed2f3e8983 typescript tsx)
odin_ts_grammar(go tree-sitter/tree-sitter-go v0.25.0
	2dc241b97872c53195e01b86542b411a3c1a6201d9c946c78d5c60c063bba1ef .)
odin_ts_grammar(rust tree-sitter/tree-sitter-rust v0.24.2
	061e90a539a55a6aa65dceb0ad6425c50ab1a6e3e6d4ba430e2795ed4550f10e .)
odin_ts_grammar(c tree-sitter/tree-sitter-c v0.24.2
	2eeb4db31f8fa0865e45488503d13403923bcb485a1bdb637abff8c42dd97364 .)
odin_ts_grammar(cpp tree-sitter/tree-sitter-cpp v0.23.4
	7a2c55afe3028f4105f25762ea58cc16537d1f5a1dcd9cca90410b3cd5d46051 .)
odin_ts_grammar(java tree-sitter/tree-sitter-java v0.23.5
	cb199e0faae4b2c08425f88cbb51c1a9319612e7b96315a174a624db9bf3d9f0 .)
odin_ts_grammar(csharp tree-sitter/tree-sitter-c-sharp v0.25.2
	36f5d9e85ee29c7b90cefc31901f011f11181699f7e4329d8dbaedecd4fa67b5 .)
odin_ts_grammar(ruby tree-sitter/tree-sitter-ruby v0.23.1
	e7e49577ddc1f2de8e42d42353b477e338c15bbb95b2558e123ddc13d88789f0 .)
odin_ts_grammar(php tree-sitter/tree-sitter-php v0.26.0
	f3693c50874f812db72597ad3706d78c779d65b9670bbd3fca888235492db598 php)
odin_ts_grammar(bash tree-sitter/tree-sitter-bash v0.25.1
	2e785a761225b6c433410ef9c7b63cfb0a4e83a35a19e0f2aec140b42c06b52d .)
odin_ts_grammar(kotlin fwcd/tree-sitter-kotlin 0.3.8
	7dd60975786bf9cb4be6a5176f5ccb5fed505f9929a012da30762505b1015669 .)
