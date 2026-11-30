#!/usr/bin/env bash
set -euo pipefail

usage() {
    printf 'Usage: %s PACKAGE_ROOT --stage EXISTING_DIRECTORY | PACKAGE_ROOT --apply\n' "$0" >&2
    exit 2
}

[[ $# -ge 2 ]] || usage
package=$(realpath -e -- "$1")
mode=$2
target=

case "$mode" in
    --stage)
        [[ $# -eq 3 ]] || usage
        target=$(realpath -e -- "$3")
        [[ -d "$target" && "$target" != / ]] || usage
        ;;
    --apply)
        [[ $# -eq 2 ]] || usage
        if [[ $EUID -ne 0 || ! -d /run/systemd/system ]] || ! command -v systemctl >/dev/null; then
            printf 'Live installation requires root on a host running systemd.\n' >&2
            exit 1
        fi
        state=$(systemctl show iot-gateway.service --property ActiveState --value)
        case "$state" in
            inactive|failed) ;;
            *) printf 'Stop iot-gateway.service before installing an update (state: %s).\n' "$state" >&2; exit 1 ;;
        esac
        ;;
    *) usage ;;
esac

assets="$package/share/embedded-linux-iot-gateway/deploy"
binary="$package/bin/iot_gateway"
if [[ ! -x "$binary" || ! -f "$assets/gateway.json" || ! -f "$assets/iot-gateway.service" ]]; then
    printf 'Incomplete deployment package: %s\n' "$package" >&2
    exit 1
fi

# --help exercises the ELF loader and dynamic libraries without touching configuration.
"$binary" --help >/dev/null

bin_path="$target/usr/local/bin/iot_gateway"
unit_path="$target/etc/systemd/system/iot-gateway.service"
config_path="$target/etc/embedded-linux-iot-gateway/gateway.json"
install -d -m 0755 -- "${bin_path%/*}" "${unit_path%/*}" "${config_path%/*}"
install -m 0755 -- "$binary" "$bin_path"
install -m 0644 -- "$assets/iot-gateway.service" "$unit_path"

if [[ -e "$config_path" || -L "$config_path" ]]; then
    printf 'Preserved existing configuration: %s\n' "$config_path"
else
    install -m 0644 -- "$assets/gateway.json" "$config_path"
fi

if [[ "$mode" == --apply ]]; then
    systemctl daemon-reload
fi
printf 'Installed gateway files under %s\n' "${target:-/}"
