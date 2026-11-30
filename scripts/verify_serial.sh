#!/usr/bin/env bash
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${1:-$root/build-linux}"
gateway="$build_dir/iot_gateway"

if [[ ! -x "$gateway" ]]; then
    printf 'Gateway executable missing: %s\nBuild it first or pass the build directory.\n' "$gateway" >&2
    exit 1
fi

python3 "$root/tests/test_gateway.py" pty "$gateway" "$root/config/gateway.json"
python3 "$root/tests/test_gateway.py" shutdown "$gateway" "$root/config/gateway.json"
python3 "$root/tests/test_gateway.py" reconnect "$gateway" "$root/config/gateway.json"
