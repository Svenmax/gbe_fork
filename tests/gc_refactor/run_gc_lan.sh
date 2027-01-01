#!/usr/bin/env bash
# Only run the two real peers in a fresh network namespace with loopback.
set -euo pipefail
work=$(realpath "$1")
[[ -x "$work/test_gc_integration" ]]
# Optionally replace either or both Linux peers by the Windows build.
wine_peer=${LAN_WINE_PEER:-none}
case "$wine_peer" in
    none) ;;
    host|guest|both)
        cmake --build build/project/msvc/win_release --parallel "${JOBS:-3}" --target test_gc_integration
        cp build/win/msvc/release/tests/gc_refactor/test_gc_integration_x64.exe "$work/"
        ;;
    *) echo 'Expected LAN_WINE_PEER=none, host, guest or both' >&2; exit 2 ;;
esac
if [[ ${GITHUB_ACTIONS:-} == true ]]; then
    # Hosted Ubuntu can restrict user namespaces. Drop privileges before
    # running any test code and only use sudo to create the network.
    isolate=(sudo unshare --net bash -ec 'ip link set lo up
        exec setpriv --reuid="$SUDO_UID" --regid="$SUDO_GID" --init-groups bash -s -- "$@"' _)
else
    isolate=(unshare --user --map-root-user --net bash -ec 'ip link set lo up
        exec bash -s -- "$@"' _)
fi

"${isolate[@]}" "$work" "${LAN_ROUNDS:-1}" "$wine_peer" "${WINE:-wine}" <<'LAN'
set -euo pipefail
# On hosted runners sudo resets the environment before dropping privileges.
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1}"
unset GseSavePath

cd "$1"
wine_peer=$3
wine_cmd=$4
[[ $2 =~ ^[1-9][0-9]*$ ]]
run_peer() (
    role=$1
    mkdir -p "$round/$role/steam_settings"
    cp -R steam_settings/csgo "$round/$role/steam_settings/"
    if [[ $wine_peer == both || $wine_peer == "$role" ]]; then
        ln test_gc_integration_x64.exe "$round/$role/"
        command_line=("$wine_cmd" ./test_gc_integration_x64.exe)
    else
        ln test_gc_integration "$round/$role/"
        command_line=(./test_gc_integration)
    fi
    cd "$round/$role"
    printf '[main::connectivity]\nlisten_port=%s\n' "$2" > steam_settings/configs.main.ini
    printf '127.0.0.1:%s\n' "$3" > steam_settings/custom_broadcasts.txt
    printf '[user::general]\naccount_name=%s\naccount_steamid=%s\n[user::saves]\nlocal_save_path=saves\n' \
        "$role" "$4" > steam_settings/configs.user.ini
    export HOME="$PWD" XDG_DATA_HOME="$PWD"
    exec timeout 90 "${command_line[@]}" "$role"
)
for ((iteration=1; iteration<=$2; ++iteration)); do
  for app in 570 730 4465480; do
    export SteamAppId="$app" SteamGameId="$app"
    round="$iteration-$app"
    echo "LAN round $iteration, AppID $app, Wine peer $wine_peer"
    run_peer host 47580 47581 76561198000000001 &
    host=$!
    run_peer guest 47581 47580 76561198000000002 &
    guest=$!
    status=0
    wait "$host" || status=1
    wait "$guest" || status=1
    ((status == 0)) || exit "$status"
  done
done
LAN
