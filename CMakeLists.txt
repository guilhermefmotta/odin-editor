cmake_minimum_required(VERSION 3.21)
project(custom_editor LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Windows: the C/C++ runtime linked into the executable (no Visual C++
# Redistributable to install); set before any target, Raven and libvterm included.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Raven as a subproject: the library only, none of its programs.
set(RAVEN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(RAVEN_BUILD_WEB OFF CACHE BOOL "" FORCE)
# Small additions to Raven the editor needs (git blame column...), kept as patches
# over the pinned submodule and applied once at configure time.
find_package(Git QUIET)
file(GLOB RAVEN_PATCHES "${CMAKE_CURRENT_SOURCE_DIR}/patches/raven/*.patch")
list(SORT RAVEN_PATCHES)
foreach(patch IN LISTS RAVEN_PATCHES)
	if(NOT GIT_FOUND)
		message(FATAL_ERROR "git is needed to apply ${patch} to third_party/raven")
	endif()
	# a patch that applies is not there yet (asking the reverse question fails
	# once a later patch touched the same lines)
	execute_process(COMMAND "${GIT_EXECUTABLE}" apply --check "${patch}"
		WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/raven"
		RESULT_VARIABLE patch_missing OUTPUT_QUIET ERROR_QUIET)
	if(patch_missing EQUAL 0)
		execute_process(COMMAND "${GIT_EXECUTABLE}" apply "${patch}"
			WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/third_party/raven"
			RESULT_VARIABLE patch_result ERROR_VARIABLE patch_error)
		if(NOT patch_result EQUAL 0)
			message(FATAL_ERROR "cannot apply ${patch} to third_party/raven: ${patch_error}")
		endif()
		message(STATUS "Raven: applied ${patch}")
	endif()
endforeach()
add_subdirectory(third_party/raven EXCLUDE_FROM_ALL)
add_subdirectory(third_party/libvterm EXCLUDE_FROM_ALL)
# the repositories' status in process (src/git/status_engine)
include(cmake/libgit2.cmake)

file(GLOB_RECURSE EDITOR_SOURCES CONFIGURE_DEPENDS
	${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)

# ui/ compiled into the executable (src/core/assets.hpp): a release is one file
file(GLOB_RECURSE EDITOR_UI_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ui/*)
set(EDITOR_EMBEDDED_UI ${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_ui.cpp)
add_custom_command(OUTPUT ${EDITOR_EMBEDDED_UI}
	COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/ui -DOUT=${EDITOR_EMBEDDED_UI}
		-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_files.cmake
	DEPENDS ${EDITOR_UI_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_files.cmake
	COMMENT "Embedding ui/"
	VERBATIM)

add_executable(editor ${EDITOR_SOURCES} ${EDITOR_EMBEDDED_UI})
target_include_directories(editor PRIVATE src)
target_link_libraries(editor PRIVATE raven::raven vterm editor_libgit2)
set_target_properties(editor PROPERTIES OUTPUT_NAME custom_editor)

if(WIN32)
	# a GUI program: no console window
	set_target_properties(editor PROPERTIES WIN32_EXECUTABLE ON)
	target_compile_definitions(editor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
	if(MSVC)
		# int main() in a GUI program
		target_link_options(editor PRIVATE /ENTRY:mainCRTStartup)
	endif()
	# UTF-8 as the process code page (paths with accents through narrow strings,
	# getenv, std::filesystem), per-monitor DPI, long paths
	if(MINGW)
		# windres embeds the manifest; one static executable (no libstdc++ / libgcc / winpthread DLLs)
		target_sources(editor PRIVATE src/app/custom_editor_mingw.rc)
		target_link_options(editor PRIVATE -static -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
		# the libraries MSVC takes from #pragma comment(lib, ...)
		target_link_libraries(editor PRIVATE ws2_32)
	else()
		target_sources(editor PRIVATE src/app/custom_editor.manifest src/app/custom_editor.rc)
	endif()
elseif(APPLE)
	# core/power: the sleep assertion while a session works
	target_link_libraries(editor PRIVATE "-framework IOKit" "-framework CoreFoundation")
elseif(UNIX AND NOT APPLE)
	# runs on other distributions than the one it was built on
	target_link_options(editor PRIVATE -static-libstdc++ -static-libgcc)
endif()

# Debug builds read the interface from the source tree (saving an .xml reloads the window live);
# other builds use the copy compiled into the executable.
target_compile_definitions(editor PRIVATE $<$<CONFIG:Debug>:EDITOR_UI_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ui">)

# stb_image_write: third-party code, its warnings are not ours
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/core/png_encode.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>")

if(MSVC)
	target_compile_options(editor PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
else()
	target_compile_options(editor PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
endif()

install(TARGETS editor RUNTIME DESTINATION .)

# Tests: unit tests of the core (no GPU) and the paste stress test (needs a Vulkan driver).
option(EDITOR_BUILD_TESTS "Build the editor's tests" OFF)
if(EDITOR_BUILD_TESTS)
	enable_testing()
	add_subdirectory(tests)
endif()
