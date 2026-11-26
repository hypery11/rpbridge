# rpbridge: headless PS5 Remote Play client based on libchiaki (chiaki-ng).
# License: chiaki-ng is AGPL-3.0 (LicenseRef-AGPL-3.0-only-OpenSSL); rpbridge links against it and is therefore also released under AGPL-3.0.
#
# Normally built with scripts/build.sh; manual build:
#   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
#         -DPYTHON_EXECUTABLE=third_party/.nanopb-venv/bin/python
#   cmake --build build --target rpbridge
cmake_minimum_required(VERSION 3.20)

project(rpbridge VERSION 0.1.0 LANGUAGES C)

if(NOT APPLE)
	message(FATAL_ERROR "rpbridge supports macOS only (VideoToolbox, CLOCK_UPTIME_RAW)")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(RPB_CHIAKI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/chiaki-ng" CACHE PATH "chiaki-ng source directory (v1.10.1)")
get_filename_component(RPB_CHIAKI_DIR "${RPB_CHIAKI_DIR}" ABSOLUTE)
if(NOT EXISTS "${RPB_CHIAKI_DIR}/lib/include/chiaki/session.h")
	message(FATAL_ERROR "chiaki-ng source not found: ${RPB_CHIAKI_DIR} (run scripts/build.sh first)")
endif()

# ---------------- Minimal libchiaki configuration: build the library only ----------------
# Defaults are set with CACHE (without FORCE), so -D on the command line can still override them.
# chiaki-ng's CMakeLists declares cmake_minimum_required(3.10), so option() ignores normal variables (CMP0077 OLD); they must be written to the cache.
set(CHIAKI_ENABLE_TESTS OFF CACHE BOOL "chiaki tests")
set(CHIAKI_ENABLE_CLI OFF CACHE BOOL "chiaki-cli")
set(CHIAKI_ENABLE_GUI OFF CACHE BOOL "chiaki Qt GUI")
set(CHIAKI_ENABLE_ANDROID OFF CACHE BOOL "Android")
set(CHIAKI_ENABLE_BOREALIS OFF CACHE BOOL "Switch/Borealis")
set(CHIAKI_ENABLE_SETSU OFF CACHE STRING "setsu (Linux touchpad)")
set(CHIAKI_ENABLE_STEAMDECK_NATIVE OFF CACHE STRING "Steam Deck native gyro/rumble")
set(CHIAKI_ENABLE_STEAM_SHORTCUT OFF CACHE BOOL "Steam shortcut (needs the cpp-steam-tools submodule)")
set(CHIAKI_ENABLE_SPEEX OFF CACHE STRING "Microphone echo cancellation")
set(CHIAKI_ENABLE_PI_DECODER OFF CACHE STRING "Raspberry Pi decoder")
set(CHIAKI_ENABLE_FFMPEG_DECODER ON CACHE STRING "FFmpeg decoder (VideoToolbox)")
set(CHIAKI_LIB_ENABLE_OPUS OFF CACHE BOOL "Opus (audio is dropped, not needed)")
set(CHIAKI_LIB_ENABLE_MBEDTLS OFF CACHE BOOL "mbedtls (OpenSSL 3 is used)")
set(CHIAKI_USE_SYSTEM_JERASURE OFF CACHE STRING "Use the jerasure submodule")
set(CHIAKI_USE_SYSTEM_NANOPB OFF CACHE STRING "Use the nanopb submodule")
set(CHIAKI_USE_SYSTEM_CURL OFF CACHE STRING "Use the curl submodule (needs WebSocket)")

# The curl submodule is only used for PSN (internet) connections; LAN mode does not need it. Disable auto-detected optional dependencies
# so the static libcurl does not pick up a pile of extra link dependencies just because nghttp2/libssh2/libpsl/libidn2 happen to be installed.
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "")
set(CURL_USE_LIBSSH OFF CACHE BOOL "")
set(CURL_USE_LIBPSL OFF CACHE BOOL "")
set(USE_LIBIDN2 OFF CACHE BOOL "")
set(USE_NGHTTP2 OFF CACHE BOOL "")
set(USE_NGTCP2 OFF CACHE BOOL "")
set(USE_QUICHE OFF CACHE BOOL "")
set(USE_MSH3 OFF CACHE BOOL "")
set(CURL_BROTLI OFF CACHE STRING "")
set(CURL_ZSTD OFF CACHE STRING "")
set(CURL_USE_GSSAPI OFF CACHE BOOL "")
set(ENABLE_ARES OFF CACHE BOOL "")

add_subdirectory("${RPB_CHIAKI_DIR}" "${CMAKE_BINARY_DIR}/chiaki-ng" EXCLUDE_FROM_ALL)

# ---------------- rpbridge itself ----------------
# chiaki-ng v1.10.1 forces the cached deployment target to 13.0, but Homebrew dylibs are built for the local macOS,
# which causes constant warnings at link time. rpbridge is built on the Mac it runs on anyway, so this directory uses the local macOS major version instead.
# (chiaki-ng overwrites CMAKE_OSX_DEPLOYMENT_TARGET with CACHE FORCE, so RPB_MACOS_DEPLOYMENT_TARGET is provided separately for user overrides.)
if(NOT RPB_MACOS_DEPLOYMENT_TARGET)
	execute_process(COMMAND sw_vers -productVersion OUTPUT_VARIABLE _rpb_macos OUTPUT_STRIP_TRAILING_WHITESPACE)
	string(REGEX MATCH "^[0-9]+" _rpb_macos_major "${_rpb_macos}")
	if(_rpb_macos_major)
		set(RPB_MACOS_DEPLOYMENT_TARGET "${_rpb_macos_major}.0" CACHE STRING "rpbridge macOS deployment target (default: this Mac's major version)")
	endif()
endif()
if(RPB_MACOS_DEPLOYMENT_TARGET)
	set(CMAKE_OSX_DEPLOYMENT_TARGET "${RPB_MACOS_DEPLOYMENT_TARGET}")
endif()

find_package(PkgConfig REQUIRED)
find_package(SDL2 CONFIG REQUIRED)
pkg_check_modules(RPB_JSONC REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(RPB_AV REQUIRED IMPORTED_TARGET libavcodec libavutil)

add_executable(rpbridge
	src/main.c
	src/util.c
	src/log.c
	src/shm_ring.c
	src/udp_io.c
	src/arbiter.c
	src/control.c
	src/gamepad.c
	src/registration.c
	src/video.c
	src/content_fp.c
	src/keepalive.c
	src/cmd_discover.c
	src/cmd_register.c
	src/cmd_wake.c
	src/cmd_run.c
	src/cmd_selftest.c
	src/cmd_decodetest.c)

set_target_properties(rpbridge PROPERTIES
	C_STANDARD 11
	C_STANDARD_REQUIRED ON
	C_EXTENSIONS ON
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

target_include_directories(rpbridge PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/include"
	"${CMAKE_CURRENT_SOURCE_DIR}/src")

# chiaki-ng's version number is only defined in its own directory scope, so read it from its CMakeLists.txt here
file(STRINGS "${RPB_CHIAKI_DIR}/CMakeLists.txt" _rpb_chiaki_ver REGEX "^set\\(CHIAKI_VERSION_(MAJOR|MINOR|PATCH) [0-9]+\\)")
string(REGEX REPLACE ".*MAJOR ([0-9]+).*MINOR ([0-9]+).*PATCH ([0-9]+).*" "\\1.\\2.\\3" RPB_CHIAKI_VERSION "${_rpb_chiaki_ver}")
message(STATUS "rpbridge: libchiaki ${RPB_CHIAKI_VERSION} (${RPB_CHIAKI_DIR})")

target_compile_definitions(rpbridge PRIVATE
	SDL_MAIN_HANDLED
	RPBRIDGE_VERSION="${PROJECT_VERSION}"
	RPBRIDGE_CHIAKI_VERSION="${RPB_CHIAKI_VERSION}")

target_compile_options(rpbridge PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

target_link_libraries(rpbridge PRIVATE
	chiaki-lib
	SDL2::SDL2
	PkgConfig::RPB_JSONC
	PkgConfig::RPB_AV
	"-framework CoreFoundation"
	"-framework CoreVideo")

# ---------------- Unit tests (arbitration rule boundaries, registration file load/save) ----------------
add_executable(rpbridge_unit_tests EXCLUDE_FROM_ALL
	tests/unit_tests.c
	src/arbiter.c
	src/content_fp.c
	src/keepalive.c
	src/registration.c
	src/util.c
	src/log.c)
set_target_properties(rpbridge_unit_tests PROPERTIES
	C_STANDARD 11
	C_EXTENSIONS ON
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(rpbridge_unit_tests PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/include"
	"${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_options(rpbridge_unit_tests PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
target_link_libraries(rpbridge_unit_tests PRIVATE chiaki-lib PkgConfig::RPB_JSONC)
