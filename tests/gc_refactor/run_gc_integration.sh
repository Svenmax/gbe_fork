#!/usr/bin/env bash
# Reuse api_regular objects so these tests exercise both production GCs.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/steam_settings"
printf '[main::connectivity]\ndisable_networking=1\noffline=1\n' > "$work/steam_settings/configs.main.ini"
printf '[user::saves]\nlocal_save_path=saves\n' > "$work/steam_settings/configs.user.ini"
unset GseSavePath
export SteamAppId=570 SteamGameId=570

if [[ ${1:-} == --wine ]]; then
    config=${2:-release}
    case "$config" in
        release|debug) ;;
        *) echo 'Expected release or debug' >&2; exit 2 ;;
    esac
    cmake --build "build/project/msvc/win_$config" --parallel "${JOBS:-3}" --target test_gc_integration
    cp "build/win/msvc/$config/tests/gc_refactor/test_gc_integration_x64.exe" "$work/"
    cd "$work"
    "${WINE:-wine}" ./test_gc_integration_x64.exe
    exit
fi

make -C build/project/gmake/linux/api_regular -j"${JOBS:-3}" config="${1:-release_x64}" \
    work="$work" -f Makefile -f - integration <<'MAKE'
.PHONY: integration
integration: $(OBJECTS)
	@$(CXX) $(ALL_CXXFLAGS) -c ../../../../../tests/gc_refactor/test_gc_integration.cpp -o $(work)/integration.o
	@$(CXX) -o $(work)/test_gc_integration $(work)/integration.o $(OBJECTS) $(filter -L% -m%,$(ALL_LDFLAGS)) $(LIBS) -l:libasound.so.2
MAKE

cd "$work"
HOME="$work" XDG_DATA_HOME="$work" ./test_gc_integration
