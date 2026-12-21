#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

function help_page() {
  cat <<'EOF'
Usage: ./build_win_cross.sh [options] [make_targets...]

Cross-compile Windows Steam Emulator DLLs/tools on Linux via MinGW-w64 (posix).

Options:
  --deps         Extract & cross-compile Windows third-party static libraries
  --64           Build 64-bit Windows targets (default if neither --64 nor --32 is passed)
  --32           Build 32-bit Windows targets (steam_api.dll, steamclient.dll, etc.)
  --debug        Build debug configuration instead of release (or pass both --release --debug)
  --release      Build release configuration (default)
  --genproto     Force regenerating protobuf C++ sources even if proto_gen/win exists
  --nogen        Skip regenerating Premake Makefiles and .proto C++ files
  --j N          Parallel build jobs (default: 2 on low-memory machines)
  --help         Show this help message

Default target if none specified:
  api_regular (outputs build/win/gmake/<cfg>/regular/x64/steam_api64.dll
               or      build/win/gmake/<cfg>/regular/x86/steam_api.dll)

Examples:
  ./build_win_cross.sh --deps                  # First-time build of x64 deps + steam_api64.dll
  ./build_win_cross.sh                         # Incremental rebuild of release steam_api64.dll
  ./build_win_cross.sh api_experimental steamclient_experimental
  ./build_win_cross.sh --32 --deps             # Build 32-bit deps + steam_api.dll
EOF
}

BUILD_DEPS=0
GEN_PROJECT=1
FORCE_GENPROTO=0
BUILD_64=0
BUILD_32=0
BUILD_RELEASE=0
BUILD_DEBUG=0
BUILD_JOBS=2
TARGETS=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deps)
      BUILD_DEPS=1
      shift
      ;;
    --64)
      BUILD_64=1
      shift
      ;;
    --32)
      BUILD_32=1
      shift
      ;;
    --release)
      BUILD_RELEASE=1
      shift
      ;;
    --debug)
      BUILD_DEBUG=1
      shift
      ;;
    --genproto)
      FORCE_GENPROTO=1
      shift
      ;;
    --nogen)
      GEN_PROJECT=0
      shift
      ;;
    --j)
      BUILD_JOBS="${2:?missing value for --j}"
      shift 2
      ;;
    --help|-h)
      help_page
      exit 0
      ;;
    *)
      TARGETS+=("$1")
      shift
      ;;
  esac
done

if [[ $BUILD_64 -eq 0 && $BUILD_32 -eq 0 ]]; then
  BUILD_64=1
fi
if [[ $BUILD_RELEASE -eq 0 && $BUILD_DEBUG -eq 0 ]]; then
  BUILD_RELEASE=1
fi
if [[ ${#TARGETS[@]} -eq 0 ]]; then
  TARGETS=("api_regular")
fi

if [[ $BUILD_64 -eq 1 ]] && ! command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
  echo "Error: x86_64-w64-mingw32-g++ not found. Install g++-mingw-w64-x86-64-posix." >&2
  exit 1
fi
if [[ $BUILD_32 -eq 1 ]] && ! command -v i686-w64-mingw32-g++ >/dev/null 2>&1; then
  echo "Error: i686-w64-mingw32-g++ not found. Install g++-mingw-w64-i686-posix." >&2
  exit 1
fi

PREMAKE_EXE="./third-party/common/linux/premake/premake5"
if [[ ! -f "$PREMAKE_EXE" ]]; then
  echo "Error: premake5 not found at $PREMAKE_EXE" >&2
  exit 1
fi
chmod +x "$PREMAKE_EXE"

if [[ $BUILD_DEPS -eq 1 ]]; then
  export CMAKE_GENERATOR="Unix Makefiles"
  DEPS_ARCH_FLAGS=()
  [[ $BUILD_64 -eq 1 ]] && DEPS_ARCH_FLAGS+=("--64-build")
  [[ $BUILD_32 -eq 1 ]] && DEPS_ARCH_FLAGS+=("--32-build")

  echo "==> Cross-compiling Windows third-party dependencies (${DEPS_ARCH_FLAGS[*]}, jobs=$BUILD_JOBS)..."
  "$PREMAKE_EXE" --file="premake5-deps.lua" --all-ext --all-build "${DEPS_ARCH_FLAGS[@]}" --j="$BUILD_JOBS" --clean --os=windows gmake

  # Clean intermediate CMake object directories after installation to save disk space
  find build/deps/win/gmake -maxdepth 4 -type d \( -name "build64" -o -name "build32" \) ! -path "*/libssq/*" -exec rm -rf {} + 2>/dev/null || true
fi

if [[ $GEN_PROJECT -eq 1 ]]; then
  EMU_BUILD_ID="$(git rev-parse --short HEAD 2>/dev/null || echo local_win)"
  PROTO_FLAG=()
  if [[ $FORCE_GENPROTO -eq 1 || ! -f proto_gen/win/dota/dota_gcmessages.pb.h || ! -f proto_gen/win/csgo/csgo_gcmessages.pb.h ]]; then
    PROTO_FLAG+=("--genproto")
  fi
  echo "==> Generating Windows gmake project files (emubuild=$EMU_BUILD_ID ${PROTO_FLAG[*]})..."
  "$PREMAKE_EXE" --file="premake5.lua" "${PROTO_FLAG[@]}" --emubuild="$EMU_BUILD_ID" --winrsrc --os=windows gmake
  sed -i 's/^\$(OBJECTS): | prebuild$/$(OBJECTS) $(RESOURCES): | prebuild/' build/project/gmake/win/*/Makefile
fi

CFGS=()
[[ $BUILD_RELEASE -eq 1 ]] && CFGS+=("release")
[[ $BUILD_DEBUG -eq 1 ]] && CFGS+=("debug")

ARCHS=()
[[ $BUILD_64 -eq 1 ]] && ARCHS+=("x64")
[[ $BUILD_32 -eq 1 ]] && ARCHS+=("x32")

for cfg in "${CFGS[@]}"; do
  for arch in "${ARCHS[@]}"; do
    if [[ "$arch" == "x64" ]]; then
      rescomp="x86_64-w64-mingw32-windres"
    else
      rescomp="i686-w64-mingw32-windres"
    fi
    echo "==> Building Windows [${cfg}_${arch}]: ${TARGETS[*]} (jobs=$BUILD_JOBS)"
    make -C build/project/gmake/win -j "$BUILD_JOBS" config="${cfg}_${arch}" RESCOMP="$rescomp" "${TARGETS[@]}"
  done
done

echo "==> Done! Built Windows artifacts:"
find build/win/gmake -type f \( -name "*.dll" -o -name "*.exe" \) | sort
