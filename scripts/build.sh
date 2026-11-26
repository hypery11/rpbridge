#!/usr/bin/env bash
# Build rpbridge (a headless PS5 Remote Play client based on libchiaki from chiaki-ng v1.10.1).
#
# Safe to run again (idempotent): installed Homebrew packages, cloned sources and a ready venv are skipped,
# and the build directory is built incrementally. The same script runs on the Mac mini M4 Pro (development) and the 13" MacBook Pro M1 (runtime).
#
# Steps:
#   1. Check/install Homebrew dependencies (list in BREW_FORMULAE)
#   2. Python venv for the nanopb generator (third_party/.nanopb-venv: grpcio-tools + protobuf)
#   3. Clone the chiaki-ng v1.10.1 tag into third_party/chiaki-ng (a pinned commit if the tag is missing),
#      and init only the submodules libchiaki needs (nanopb, jerasure, gf-complete, curl)
#   4. CMake + Ninja: build only libchiaki (GUI/CLI/tests/Steam Deck/setsu/Pi decoder/Opus/Speex off,
#      FFmpeg decoder on), then build the bridge -> build/rpbridge
#
# Usage: scripts/build.sh [--clean] [--jobs N] [--debug] [--no-install]
#   --clean       Delete build first (libchiaki is rebuilt too)
#   --jobs N      Parallel compile jobs (default: chosen by Ninja)
#   --debug       CMAKE_BUILD_TYPE=Debug
#   --no-install  Only check Homebrew packages; fail if any are missing instead of installing them
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# ---------------- Pinned versions ----------------
CHIAKI_REPO="https://github.com/chiaki-ng/chiaki-ng.git"
CHIAKI_TAG="v1.10.1"
CHIAKI_TAG_COMMIT="f30da0aaeb96fc0026cc03683153f682352e7d7c"      # v1.10.1^{} (2026-11-03)
CHIAKI_FALLBACK_COMMIT="43728af2e639fecb8a7af1cd68c29820a40de973" # main 2026-11-03 (~v1.10.1, lib/ identical to the tag)
CHIAKI_DIR="$ROOT/third_party/chiaki-ng"
# libchiaki needs only these four submodules (test/munit, cpp-steam-tools, oboe, borealis are not needed)
CHIAKI_SUBMODULES="third-party/nanopb third-party/jerasure third-party/gf-complete third-party/curl"

VENV="$ROOT/third_party/.nanopb-venv"
BUILD_DIR="$ROOT/build"

# Homebrew dependencies (verified 2026-11 on macOS 27.2 / Homebrew 7):
#   cmake 4.x, ninja, pkgconf (pkg-config)   build tools
#   ffmpeg                                   libavcodec/libavutil (VideoToolbox hardware decoding)
#   openssl@3                                crypto library for libchiaki and the curl submodule (openssl@4 cannot be used, see the note below)
#   json-c, miniupnpc, libevent              required libchiaki dependencies (the PSN/UPnP code is always compiled in)
#   protobuf                                 protoc (generates the takion protocol descriptions)
#   sdl2-compat                              SDL2 API (SDL3 underneath) -> physical controller
#   python@3.12                              venv for the nanopb generator
BREW_FORMULAE="cmake ninja pkgconf ffmpeg openssl@3 json-c miniupnpc libevent protobuf sdl2-compat python@3.12"

BUILD_TYPE=Release
CLEAN=0
JOBS=""
INSTALL=1

log() { printf '\033[1;34m[build]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[build] warning: \033[0m%s\n' "$*" >&2; }
die() { printf '\033[1;31m[build] error: \033[0m%s\n' "$*" >&2; exit 1; }

while [ $# -gt 0 ]; do
	case "$1" in
		--clean) CLEAN=1 ;;
		--debug) BUILD_TYPE=Debug ;;
		--no-install) INSTALL=0 ;;
		--jobs) shift; [ $# -gt 0 ] || die "--jobs needs a number"; JOBS="$1" ;;
		--jobs=*) JOBS="${1#--jobs=}" ;;
		-h|--help) sed -n '2,24p' "$0"; exit 0 ;;
		*) die "Unknown option: $1 (see --help)" ;;
	esac
	shift
done

# ---------------- 0. Environment ----------------
[ "$(uname -s)" = "Darwin" ] || die "Only macOS is supported"
[ "$(uname -m)" = "arm64" ] || warn "This Mac is not Apple silicon ($(uname -m)); untested"
xcrun --find clang >/dev/null 2>&1 || die "clang not found: install Xcode or the Command Line Tools first (xcode-select --install)"
command -v git >/dev/null 2>&1 || die "git not found"

BREW="$(command -v brew || true)"
if [ -z "$BREW" ] && [ -x /opt/homebrew/bin/brew ]; then
	BREW=/opt/homebrew/bin/brew
fi
[ -n "$BREW" ] || die "Homebrew not found (https://brew.sh)"
BREW_PREFIX="$("$BREW" --prefix)"
export PATH="$BREW_PREFIX/bin:$PATH"

# Do not let brew install also update, upgrade or clean up other packages (this machine also hosts other people's builds)
export HOMEBREW_NO_AUTO_UPDATE=1
export HOMEBREW_NO_INSTALL_UPGRADE=1
export HOMEBREW_NO_INSTALLED_DEPENDENTS_CHECK=1
export HOMEBREW_NO_INSTALL_CLEANUP=1
export HOMEBREW_NO_ENV_HINTS=1

# If /opt/homebrew/include contains openssl@4 headers, they override openssl@3 via CPATH (the curl submodule only works with 3)
unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH

# ---------------- 1. Homebrew packages ----------------
log "Checking Homebrew packages: $BREW_FORMULAE"
MISSING=""
for f in $BREW_FORMULAE; do
	if ! "$BREW" list --versions "$f" >/dev/null 2>&1; then
		# older Homebrew versions name the SDL2 formula sdl2
		if [ "$f" = "sdl2-compat" ] && "$BREW" list --versions sdl2 >/dev/null 2>&1; then
			continue
		fi
		MISSING="$MISSING $f"
	fi
done
if [ -n "$MISSING" ]; then
	if [ "$INSTALL" = 1 ]; then
		log "Installing missing packages:$MISSING"
		# shellcheck disable=SC2086
		"$BREW" install $MISSING
	else
		die "Missing Homebrew packages:${MISSING} (drop --no-install to let the script install them)"
	fi
else
	log "All Homebrew packages are installed"
fi
OPENSSL_PREFIX="$("$BREW" --prefix openssl@3)"
[ -f "$OPENSSL_PREFIX/lib/libcrypto.dylib" ] || die "openssl@3 not found (${OPENSSL_PREFIX})"
for m in libavcodec libavutil json-c miniupnpc libevent; do
	pkg-config --exists "$m" || die "pkg-config cannot find $m"
done
command -v protoc >/dev/null 2>&1 || die "protoc not found (brew install protobuf)"
PY312="$("$BREW" --prefix python@3.12)/bin/python3.12"
[ -x "$PY312" ] || PY312="$(command -v python3.12 || true)"
[ -n "$PY312" ] || die "python3.12 not found"

# ---------------- 2. Python venv for the nanopb generator ----------------
venv_ok() { [ -x "$VENV/bin/python" ] && "$VENV/bin/python" -c 'import google.protobuf, grpc_tools.protoc' >/dev/null 2>&1; }
if venv_ok; then
	log "nanopb venv is ready (${VENV})"
else
	log "Creating the nanopb venv (${VENV}: grpcio-tools bundles a matching protoc, independent of the Homebrew protoc version)"
	rm -rf "$VENV"
	mkdir -p "$ROOT/third_party"
	if command -v uv >/dev/null 2>&1; then
		uv venv --quiet --python "$PY312" "$VENV"
		uv pip install --quiet --python "$VENV/bin/python" grpcio-tools protobuf
	else
		"$PY312" -m venv "$VENV"
		"$VENV/bin/python" -m pip install --quiet --upgrade pip
		"$VENV/bin/python" -m pip install --quiet grpcio-tools protobuf
	fi
	venv_ok || die "Could not create the nanopb venv"
fi

# ---------------- 3. chiaki-ng source ----------------
remote_tag_commit() {
	git ls-remote --tags "$CHIAKI_REPO" "refs/tags/$CHIAKI_TAG" "refs/tags/$CHIAKI_TAG^{}" 2>/dev/null \
		| awk -v t="refs/tags/$CHIAKI_TAG" '$2==t"^{}"{p=$1} $2==t{q=$1} END{print (p!="" ? p : q)}'
}

checkout_pinned() {
	# check out the pinned version in an existing or newly created repo (tag preferred, otherwise the pinned commit)
	local tag_commit
	tag_commit="$(remote_tag_commit || true)"
	if [ -n "$tag_commit" ]; then
		if [ "$tag_commit" != "$CHIAKI_TAG_COMMIT" ]; then
			warn "Remote tag $CHIAKI_TAG points to ${tag_commit}, not the recorded $CHIAKI_TAG_COMMIT (was the tag moved?)"
		fi
		log "Tag $CHIAKI_TAG exists (${tag_commit})"
		git -C "$CHIAKI_DIR" fetch --quiet --depth 1 origin "refs/tags/$CHIAKI_TAG:refs/tags/$CHIAKI_TAG"
		git -C "$CHIAKI_DIR" -c advice.detachedHead=false checkout --quiet --detach "refs/tags/$CHIAKI_TAG"
	else
		warn "Tag ${CHIAKI_TAG} not found; using pinned commit $CHIAKI_FALLBACK_COMMIT"
		git -C "$CHIAKI_DIR" fetch --quiet --depth 1 origin "$CHIAKI_FALLBACK_COMMIT"
		git -C "$CHIAKI_DIR" -c advice.detachedHead=false checkout --quiet --detach FETCH_HEAD
	fi
}

if [ -d "$CHIAKI_DIR/.git" ]; then
	HEAD_COMMIT="$(git -C "$CHIAKI_DIR" rev-parse HEAD)"
	if [ "$HEAD_COMMIT" = "$CHIAKI_TAG_COMMIT" ] || [ "$HEAD_COMMIT" = "$CHIAKI_FALLBACK_COMMIT" ]; then
		log "chiaki-ng is already at the pinned version (${HEAD_COMMIT}); skipping clone"
	else
		if [ -n "$(git -C "$CHIAKI_DIR" status --porcelain --untracked-files=no)" ]; then
			die "third_party/chiaki-ng is at $HEAD_COMMIT with uncommitted changes; resolve them (or delete the directory) and run again"
		fi
		warn "third_party/chiaki-ng is at ${HEAD_COMMIT}; switching to the pinned version"
		checkout_pinned
	fi
else
	[ ! -e "$CHIAKI_DIR" ] || die "$CHIAKI_DIR exists but is not a git repo; delete it and run again"
	mkdir -p "$ROOT/third_party"
	TAG_COMMIT="$(remote_tag_commit || true)"
	if [ -n "$TAG_COMMIT" ]; then
		[ "$TAG_COMMIT" = "$CHIAKI_TAG_COMMIT" ] || warn "Remote tag $CHIAKI_TAG points to ${TAG_COMMIT} (recorded: ${CHIAKI_TAG_COMMIT})"
		log "Cloning chiaki-ng ${CHIAKI_TAG} (${TAG_COMMIT}) -> third_party/chiaki-ng"
		git -c advice.detachedHead=false clone --quiet --depth 1 --branch "$CHIAKI_TAG" "$CHIAKI_REPO" "$CHIAKI_DIR"
	else
		warn "Tag ${CHIAKI_TAG} not found (or no network); using pinned commit $CHIAKI_FALLBACK_COMMIT"
		git init --quiet "$CHIAKI_DIR"
		git -C "$CHIAKI_DIR" remote add origin "$CHIAKI_REPO"
		git -C "$CHIAKI_DIR" fetch --quiet --depth 1 origin "$CHIAKI_FALLBACK_COMMIT"
		git -C "$CHIAKI_DIR" -c advice.detachedHead=false checkout --quiet --detach FETCH_HEAD
	fi
fi
log "chiaki-ng HEAD: $(git -C "$CHIAKI_DIR" log -1 --format='%H %cs %s')"

log "Initializing submodules (only those libchiaki needs): $CHIAKI_SUBMODULES"
# shellcheck disable=SC2086
git -C "$CHIAKI_DIR" submodule update --init --depth 1 -- $CHIAKI_SUBMODULES
git -C "$CHIAKI_DIR" submodule status -- $CHIAKI_SUBMODULES | sed 's/^/    /'

# ---------------- 4. CMake + Ninja ----------------
if [ "$CLEAN" = 1 ] && [ -d "$BUILD_DIR" ]; then
	log "--clean: deleting $BUILD_DIR"
	rm -rf "$BUILD_DIR"
fi

mkdir -p "$BUILD_DIR"
CONFIGURE_LOG="$BUILD_DIR/cmake-configure.log"
log "Configuring CMake (${BUILD_TYPE}; libchiaki library only)"
cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
	-DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
	-DRPB_CHIAKI_DIR="$CHIAKI_DIR" \
	-DPYTHON_EXECUTABLE="$VENV/bin/python" \
	-DPython_EXECUTABLE="$VENV/bin/python" \
	-DOPENSSL_ROOT_DIR="$OPENSSL_PREFIX" \
	-DOPENSSL_INCLUDE_DIR="$OPENSSL_PREFIX/include" \
	-DOPENSSL_CRYPTO_LIBRARY="$OPENSSL_PREFIX/lib/libcrypto.dylib" \
	-DOPENSSL_SSL_LIBRARY="$OPENSSL_PREFIX/lib/libssl.dylib" \
	-DCMAKE_PREFIX_PATH="$OPENSSL_PREFIX;$BREW_PREFIX" \
	-DCHIAKI_ENABLE_GUI=OFF \
	-DCHIAKI_ENABLE_CLI=OFF \
	-DCHIAKI_ENABLE_TESTS=OFF \
	-DCHIAKI_ENABLE_ANDROID=OFF \
	-DCHIAKI_ENABLE_BOREALIS=OFF \
	-DCHIAKI_ENABLE_SETSU=OFF \
	-DCHIAKI_ENABLE_STEAMDECK_NATIVE=OFF \
	-DCHIAKI_ENABLE_STEAM_SHORTCUT=OFF \
	-DCHIAKI_ENABLE_SPEEX=OFF \
	-DCHIAKI_ENABLE_PI_DECODER=OFF \
	-DCHIAKI_ENABLE_FFMPEG_DECODER=ON \
	-DCHIAKI_LIB_ENABLE_OPUS=OFF \
	-DCHIAKI_LIB_ENABLE_MBEDTLS=OFF \
	-Wno-dev >"$CONFIGURE_LOG" 2>&1 \
	|| { tail -40 "$CONFIGURE_LOG" >&2; die "CMake configure failed (full log: ${CONFIGURE_LOG})"; }
grep -E "FFMPEG Decoder|rpbridge:|Enabled SSL backends" "$CONFIGURE_LOG" | sed 's/^/    /' || true

JOBS_ARG=""
[ -z "$JOBS" ] || JOBS_ARG="-j $JOBS"

log "Building libchiaki (chiaki-lib)"
# shellcheck disable=SC2086
cmake --build "$BUILD_DIR" --target chiaki-lib $JOBS_ARG

log "Building rpbridge"
# shellcheck disable=SC2086
cmake --build "$BUILD_DIR" --target rpbridge $JOBS_ARG

BIN="$BUILD_DIR/rpbridge"
[ -x "$BIN" ] || die "$BIN not found"

log "Building and running unit tests (arbitration edge cases, registration file read/write)"
# shellcheck disable=SC2086
cmake --build "$BUILD_DIR" --target rpbridge_unit_tests $JOBS_ARG
"$BUILD_DIR/rpbridge_unit_tests" || die "Unit tests failed"
log "Done: ${BIN} ($("$BIN" --version))"
cat <<EOF

Next steps:
  build/rpbridge discover                          # find the PS5
  build/rpbridge register --help                   # register (needs the PIN shown on the PS5 and your PSN account ID)
  build/rpbridge run --wake                        # Remote Play -> /rpb_frames + UDP 47001/47002
  .venv/bin/python tests/test_selftest_interop.py     # end-to-end test, no PS5 needed
EOF
