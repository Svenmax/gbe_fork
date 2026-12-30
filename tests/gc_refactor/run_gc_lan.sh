#!/usr/bin/env bash
# Only run the two real peers in a fresh network namespace with loopback.
set -euo pipefail
work=$(realpath "$1")
[[ -x "$work/test_gc_integration" ]]
if [[ ${GITHUB_ACTIONS:-} == true ]]; then
    # Hosted Ubuntu can restrict user namespaces. Drop privileges before
    # running any test code and only use sudo to create the network.
    isolate=(sudo unshare --net bash -ec 'ip link set lo up
        exec setpriv --reuid="$SUDO_UID" --regid="$SUDO_GID" --init-groups bash -s -- "$@"' _)
else
    isolate=(unshare --user --map-root-user --net bash -ec 'ip link set lo up
        exec bash -s -- "$@"' _)
fi

"${isolate[@]}" "$work" "${LAN_ROUNDS:-1}" <<'LAN'
set -euo pipefail
# On hosted runners sudo resets the environment before dropping privileges.
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=1}"
unset GseSavePath
export SteamAppId=570 SteamGameId=570
cd "$1"
[[ $2 =~ ^[1-9][0-9]*$ ]]
run_peer() (
    role=$1
    mkdir -p "$round/$role/steam_settings"
    ln test_gc_integration "$round/$role/"
    cd "$round/$role"
    printf '[main::connectivity]\nlisten_port=%s\n' "$2" > steam_settings/configs.main.ini
    printf '127.0.0.1:%s\n' "$3" > steam_settings/custom_broadcasts.txt
    printf '[user::general]\naccount_name=%s\naccount_steamid=%s\n[user::saves]\nlocal_save_path=saves\n' \
        "$role" "$4" > steam_settings/configs.user.ini
    export HOME="$PWD" XDG_DATA_HOME="$PWD"
    exec timeout 90 ./test_gc_integration "$role"
)
for ((round=1; round<=$2; ++round)); do
    run_peer host 47580 47581 76561198000000001 &
    host=$!
    run_peer guest 47581 47580 76561198000000002 &
    guest=$!
    status=0
    wait "$host" || status=1
    wait "$guest" || status=1
    ((status == 0)) || exit "$status"
done
LAN
