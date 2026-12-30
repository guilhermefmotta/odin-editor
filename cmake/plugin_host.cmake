# odin-plugin-host (docs/plans/plugins.md G3, docs/plugins.md): the runtime of the code plugins, a
# separate program next to odin-editor, with Lua 5.4.7 (third_party/lua, VERSION.txt) built in.
#
# odin_lua: the Lua core and its safe libraries only, compiled as C++ (Lua errors become C++
# exceptions, so they unwind the host's C++ frames). liolib, loslib, loadlib, ldblib and linit are
# left out on purpose: no plugin can reach io, os, package or debug, whatever the sandbox does.
set(ODIN_LUA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua/src)
set(ODIN_LUA_SOURCES
	lapi.c lcode.c lctype.c ldebug.c ldo.c ldump.c lfunc.c lgc.c llex.c lmem.c lobject.c lopcodes.c
	lparser.c lstate.c lstring.c ltable.c ltm.c lundump.c lvm.c lzio.c
	lauxlib.c lbaselib.c lcorolib.c lmathlib.c lstrlib.c ltablib.c lutf8lib.c)
list(TRANSFORM ODIN_LUA_SOURCES PREPEND ${ODIN_LUA_DIR}/)
set_source_files_properties(${ODIN_LUA_SOURCES} PROPERTIES LANGUAGE CXX)
add_library(odin_lua STATIC ${ODIN_LUA_SOURCES})
target_include_directories(odin_lua PUBLIC ${ODIN_LUA_DIR})
set_target_properties(odin_lua PROPERTIES LINKER_LANGUAGE CXX POSITION_INDEPENDENT_CODE ON)
if(MSVC)
	# /TP: the .c files as C++ (LANGUAGE CXX alone does not change MSVC's mode for them); /EHsc: Lua's throw
	target_compile_options(odin_lua PRIVATE /W0 /TP /EHsc)
else()
	target_compile_options(odin_lua PRIVATE -w -x c++)
endif()
# the loops in C of the string and table libraries report to the plugin's budget (lua_budget.h)
set(ODIN_LUA_BUDGET ${CMAKE_CURRENT_SOURCE_DIR}/src/plugin_host/lua_budget.h)
if(MSVC)
	set(ODIN_LUA_BUDGET_OPTIONS "/FI${ODIN_LUA_BUDGET}")
else()
	set(ODIN_LUA_BUDGET_OPTIONS -include "${ODIN_LUA_BUDGET}")
endif()
set_source_files_properties(${ODIN_LUA_DIR}/lstrlib.c ${ODIN_LUA_DIR}/ltablib.c PROPERTIES
	OBJECT_DEPENDS "${ODIN_LUA_BUDGET}" COMPILE_OPTIONS "${ODIN_LUA_BUDGET_OPTIONS}")


set(ODIN_PLUGIN_HOST_SOURCES
	${CMAKE_CURRENT_SOURCE_DIR}/src/plugin_host/main.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/plugin_host/host.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/plugin_host/lua_plugin.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/plugin_host/lua_internals.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/plugins/host_protocol.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/core/json.cpp)
add_executable(odin-plugin-host ${ODIN_PLUGIN_HOST_SOURCES})
target_include_directories(odin-plugin-host PRIVATE src)
target_link_libraries(odin-plugin-host PRIVATE odin_lua)
find_package(Threads REQUIRED)
target_link_libraries(odin-plugin-host PRIVATE Threads::Threads)
if(MSVC)
	target_compile_options(odin-plugin-host PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
else()
	target_compile_options(odin-plugin-host PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
endif()
if(WIN32)
	target_compile_definitions(odin-plugin-host PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
endif()
if(MINGW)
	target_link_options(odin-plugin-host PRIVATE -static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
elseif(UNIX AND NOT APPLE)
	target_link_options(odin-plugin-host PRIVATE -static-libstdc++ -static-libgcc)
endif()
# a console program on Windows (the editor starts it with CREATE_NO_WINDOW: no window appears)

# beside odin-editor: both land in the build folder's root (no RUNTIME_OUTPUT_DIRECTORY is set), the
# editor finds it with files::executable_dir(); building the editor builds the host
if(TARGET editor)
	add_dependencies(editor odin-plugin-host)
endif()
install(TARGETS odin-plugin-host RUNTIME DESTINATION .)
