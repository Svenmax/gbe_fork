#!/usr/bin/env bash
# Public C exports shared by the x64 Linux and Windows regular API at 6f52da1d.
set -euo pipefail
export LC_ALL=C
baseline=5c1940c2a14aa9fb5a82e581cc04f364c97e9355ee0e10c62c10c6f0347b44b6
list=$(mktemp)
trap 'rm -f "$list"' EXIT
case "${1:-}" in
    *.so) nm -D --defined-only "$1" | awk '{print $3}' ;;
    *.dll) llvm-readobj --coff-exports "$1" | tr -d '\r' | awk '/^  Name: / {print $2}' ;;
    *) echo 'Expected a regular .so or .dll' >&2; exit 2 ;;
esac | grep -E '^(GetHSteam|g_pSteam|Steam|VR_)' | sort > "$list"
actual=$(sha256sum "$list" | cut -d' ' -f1)
if [[ $actual != "$baseline" ]]; then
    echo "Public export names changed vs 6f52da1d ($actual)" >&2
    cat "$list" >&2
    exit 1
fi
echo "[PASS] $(wc -l < "$list") public SDK export names match 6f52da1d"
