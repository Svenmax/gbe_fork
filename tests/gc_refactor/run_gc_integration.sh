#!/usr/bin/env bash
# Reuse api_regular objects so these tests exercise the production GC implementations.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/steam_settings"
cp -R tests/gc_refactor/csgo "$work/steam_settings/"
printf '[main::connectivity]\ndisable_networking=1\noffline=1\n' > "$work/steam_settings/configs.main.ini"
printf '[user::saves]\nlocal_save_path=saves\n' > "$work/steam_settings/configs.user.ini"
unset GseSavePath
export SteamAppId=570 SteamGameId=570

run_profiles() {
    unset GC_TEST_LEGACY
    "$@"
    mv steam_settings/csgo csgo-fixtures
    GC_TEST_CSGO_IMPORT=1 SteamAppId=730 SteamGameId=730 "$@"
    mv csgo-fixtures steam_settings/csgo
    for app in 730 4465480; do
        GC_TEST_CSGO=1 SteamAppId="$app" SteamGameId="$app" "$@"
    done
    for version in 20110413 20110414; do
        printf '{"gc_profile":"tf2","gc_version":%s}\n' "$version" > steam_settings/gc.json
        if [[ $version == 20110413 ]]; then
            GC_TEST_LEGACY=1 SteamAppId=440 SteamGameId=440 "$@"
        else
            SteamAppId=440 SteamGameId=440 "$@"
        fi
    done
}

# Exercise the actual release library with the packaged example and no game files.
run_library() {
    local app
    for app in 570 730 4465480; do
        SteamAppId="$app" SteamGameId="$app" "$@"
    done
}

if [[ ${1:-} == --native-windows || ${1:-} == --library ]]; then
    mv "$work/steam_settings/csgo" "$work/csgo-fixtures"
    cp -R post_build/steam_settings.EXAMPLE/csgo "$work/steam_settings/"
fi

if [[ ${1:-} == --native-windows ]]; then
    # Run under Git Bash on the Windows runner. Only the SDK smoke test
    # should see the DLL, so keep it out of the integration executable's path.
    cp "$2/tests/gc_refactor/test_gc_integration_x64.exe" "$work/"
    cp "$2/tests/gc_refactor/test_gc_library_x64.exe" "$2/regular/x64/steam_api64.dll" "$work/"
    cd "$work"
    run_library ./test_gc_library_x64.exe
    rm steam_api64.dll
    mv steam_settings/csgo csgo-example
    mv csgo-fixtures steam_settings/csgo
    run_profiles ./test_gc_integration_x64.exe
    exit
fi

if [[ ${1:-} == --library ]]; then
    source=tests/gc_refactor/test_gc_library.cpp
    case "${2:-}" in
        */libsteam_api.so)
            cp "$2" "$work/"
            "${CXX:-g++}" -std=c++17 -Isdk "$source" -ldl -o "$work/test_gc_library"
            cd "$work"
            HOME="$work" XDG_DATA_HOME="$work" run_library ./test_gc_library ;;
        */steam_api64.dll)
            cp "$2" "$work/"
            "${WIN_CXX:-x86_64-w64-mingw32-g++}" -std=c++17 -Isdk -static "$source" -o "$work/test_gc_library.exe"
            cd "$work"
            run_library "${WINE:-wine}" ./test_gc_library.exe ;;
        *) echo 'Expected a path to libsteam_api.so or steam_api64.dll' >&2; exit 2 ;;
    esac
    exit
fi

if [[ ${1:-} == --wine ]]; then
    config=${2:-release}
    case "$config" in
        release|debug) ;;
        *) echo 'Expected release or debug' >&2; exit 2 ;;
    esac
    cmake --build "build/project/msvc/win_$config" --parallel "${JOBS:-3}" --target test_gc_integration
    cp "build/win/msvc/$config/tests/gc_refactor/test_gc_integration_x64.exe" "$work/"
    cd "$work"
    run_profiles "${WINE:-wine}" ./test_gc_integration_x64.exe
    exit
fi

lan=false
sanitize=false
while [[ ${1:-} == --* ]]; do
    case "$1" in
        --lan) lan=true ;;
        --sanitize) sanitize=true ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

config=${1:-release_x64}
args=()
if $sanitize; then
    [[ $config == release_x64 ]] || { echo 'Sanitizers require release_x64' >&2; exit 2; }
    out="$PWD/build/gc-sanitizers"
    deps="$PWD/build/deps/linux/gmake"
    # RepeatedField annotations and Abseil hash table layout depend on ASan.
    # Build both together, separate from the regular libraries and objects.
    cmake -S "$deps/protobuf" -B "$out/deps" \
        -DCMAKE_PREFIX_PATH="$deps/zlib/install64" -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_CXX_STANDARD=17 -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY="$out/lib" \
        -DCMAKE_CXX_FLAGS_RELEASE="-DNDEBUG -O0 -g1 -fno-omit-frame-pointer -fsanitize=address" \
        -Dprotobuf_FORCE_FETCH_DEPENDENCIES=ON -DFETCHCONTENT_SOURCE_DIR_ABSL="${ABSL_SOURCE_DIR:-}" \
        -Dprotobuf_BUILD_PROTOC_BINARIES=OFF -Dprotobuf_BUILD_LIBUPB=OFF -Dprotobuf_INSTALL=OFF
    cmake --build "$out/deps" --parallel "${JOBS:-3}" --target libprotobuf
    args+=("OBJDIR=$out/api" "sanlib=$out/lib")
    export ASAN_OPTIONS="detect_leaks=1${ASAN_OPTIONS:+:$ASAN_OPTIONS}"
    export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1${UBSAN_OPTIONS:+:$UBSAN_OPTIONS}"
fi

make -C build/project/gmake/linux/api_regular -j"${JOBS:-3}" config="$config" "${args[@]}" \
    work="$work" -f Makefile -f - integration <<'MAKE'
ifneq ($(sanlib),)
SANFLAGS = -O0 -g1 -fno-omit-frame-pointer -fsanitize=address,undefined
ALL_CXXFLAGS += $(SANFLAGS)
ALL_CFLAGS += $(SANFLAGS)
EXTRA_LINK = -no-pie $(SANFLAGS) -L$(sanlib)
endif
.PHONY: integration
integration: $(OBJECTS)
	@$(CXX) $(ALL_CXXFLAGS) -c ../../../../../tests/gc_refactor/test_gc_integration.cpp -o $(work)/integration.o
	@$(CXX) -o $(work)/test_gc_integration $(work)/integration.o $(OBJECTS) $(EXTRA_LINK) $(filter -L% -m%,$(ALL_LDFLAGS)) $(LIBS)
MAKE

if $lan; then
    bash tests/gc_refactor/run_gc_lan.sh "$work"
    exit
fi

cd "$work"
HOME="$work" XDG_DATA_HOME="$work" run_profiles ./test_gc_integration
