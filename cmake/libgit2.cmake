# libgit2 (GPLv2 with the linking exception: THIRD_PARTY_NOTICES.md), static, for the repositories'
# STATUS only (src/git/status_engine): branch, ahead / behind, the changed files. Everything else
# (diff, log, commit, push, fetch...) stays on the git command line, so no network transport is
# needed: no SSH, no HTTPS, no NTLM / GSSAPI. Pinned to a release tarball and its hash.
# Defines `editor_libgit2` (an interface target: the library and its public headers).
include(FetchContent)

set(EDITOR_LIBGIT2_VERSION 1.9.7)
FetchContent_Declare(libgit2
	URL https://github.com/libgit2/libgit2/archive/refs/tags/v${EDITOR_LIBGIT2_VERSION}.tar.gz
	URL_HASH SHA256=1a4fbe7589e814777ae76b64734ad80f4ecad22cd33a22682a2aaea4ae5375e7
	DOWNLOAD_EXTRACT_TIMESTAMP ON
	EXCLUDE_FROM_ALL)

# its options, before it is configured (forced: its old policies ignore normal variables)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(USE_SSH OFF CACHE STRING "" FORCE)
set(USE_HTTPS OFF CACHE STRING "" FORCE)
set(USE_SHA1 CollisionDetection CACHE STRING "" FORCE)
set(USE_SHA256 Builtin CACHE STRING "" FORCE)
set(USE_GSSAPI OFF CACHE BOOL "" FORCE)
set(USE_NTLMCLIENT OFF CACHE BOOL "" FORCE)
set(USE_AUTH_NTLM OFF CACHE BOOL "" FORCE)
set(USE_AUTH_NEGOTIATE OFF CACHE BOOL "" FORCE)
set(USE_HTTP_PARSER builtin CACHE STRING "" FORCE)
set(REGEX_BACKEND builtin CACHE STRING "" FORCE)
set(USE_BUNDLED_ZLIB ON CACHE BOOL "" FORCE)
set(USE_XDIFF builtin CACHE STRING "" FORCE)
set(USE_THREADS ON CACHE BOOL "" FORCE)
set(SONAME OFF CACHE BOOL "" FORCE)
set(STATIC_CRT ON CACHE BOOL "" FORCE)
set(ENABLE_WERROR OFF CACHE BOOL "" FORCE)
if(NOT APPLE)
	set(USE_ICONV OFF CACHE BOOL "" FORCE)
endif()

# Its feature checks (struct stat's st_mtim...) compile in strict ISO C (our CMAKE_C_STANDARD, its
# CMAKE_C_EXTENSIONS OFF) before it adds -D_GNU_SOURCE, so glibc hides st_mtim, the check fails and
# the build stops at "GIT_USE_NSEC defined but unknown struct stat nanosecond type": the checks get
# _GNU_SOURCE too (its own sources are compiled with it)
set(_editor_required_definitions "${CMAKE_REQUIRED_DEFINITIONS}")
if(UNIX AND NOT APPLE)
	list(APPEND CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
endif()

# libgit2 asks for an old CMake (3.5.1)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_MakeAvailable(libgit2)
unset(CMAKE_POLICY_VERSION_MINIMUM)
set(CMAKE_REQUIRED_DEFINITIONS "${_editor_required_definitions}")

add_library(editor_libgit2 INTERFACE)
target_link_libraries(editor_libgit2 INTERFACE libgit2package)
target_include_directories(editor_libgit2 SYSTEM INTERFACE ${libgit2_SOURCE_DIR}/include)
