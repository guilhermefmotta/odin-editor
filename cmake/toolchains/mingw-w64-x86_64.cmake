# Cross-compiling for Windows x64 with MinGW-w64 (e.g. `brew install mingw-w64` on macOS):
#   cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/mingw-w64-x86_64.cmake
# The result is one static custom_editor.exe (scripts/build_windows_mingw.sh).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(MINGW_PREFIX x86_64-w64-mingw32)
set(CMAKE_C_COMPILER ${MINGW_PREFIX}-gcc)
set(CMAKE_CXX_COMPILER ${MINGW_PREFIX}-g++)
set(CMAKE_RC_COMPILER ${MINGW_PREFIX}-windres)

# headers and libraries of the target only, programs of the host
find_program(MINGW_GCC ${CMAKE_C_COMPILER})
get_filename_component(MINGW_BIN "${MINGW_GCC}" DIRECTORY)
get_filename_component(MINGW_ROOT "${MINGW_BIN}/../${MINGW_PREFIX}" ABSOLUTE)
set(CMAKE_FIND_ROOT_PATH "${MINGW_ROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
