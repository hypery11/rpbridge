# rpbridge：以 libchiaki（chiaki-ng）為基礎的無頭 PS5 Remote Play 用戶端。
# 授權：chiaki-ng 為 AGPL-3.0（LicenseRef-AGPL-3.0-only-OpenSSL），rpbridge 連結它，因此同樣以 AGPL-3.0 釋出。
#
# 一般用 scripts/build.sh 建置；手動建置：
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

# ---------------- libchiaki 最小設定：只建函式庫 ----------------
# 用 CACHE（不加 FORCE）設定預設值，命令列的 -D 仍可覆寫。
# chiaki-ng 的 CMakeLists 宣告 cmake_minimum_required(3.10)，option() 會忽略一般變數（CMP0077 OLD），所以必須寫進快取。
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

# 子模組 curl 只給 PSN（網際網路）連線用；LAN 模式用不到。關掉自動偵測的選用相依，
# 讓靜態 libcurl 不會因為機器上剛好裝了 nghttp2/libssh2/libpsl/libidn2 而多出一堆連結相依。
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

# ---------------- rpbridge 本體 ----------------
# chiaki-ng v1.10.1 把快取裡的部署目標強制設成 13.0，但 Homebrew 的 dylib 是針對本機 macOS 建的，
# 連結時會一直警告。rpbridge 本來就在要執行的那台 Mac 上建置，所以本目錄改用本機的 macOS 主版本。
# （chiaki-ng 用 CACHE FORCE 改寫 CMAKE_OSX_DEPLOYMENT_TARGET，所以另用 RPB_MACOS_DEPLOYMENT_TARGET 讓使用者覆寫。）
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

# chiaki-ng 的版本號只定義在它自己的目錄範圍，這裡從它的 CMakeLists.txt 讀出來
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

# ---------------- 單元測試（仲裁規則邊界、註冊檔讀寫）----------------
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
