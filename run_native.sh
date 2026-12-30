#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

# Build and run the simulated InsuBox (native_sim) with a real Bluetooth controller

usage() {
    cat <<'EOF'
Usage: ./run_native.sh [OPTIONS] [CONTROLLER]

Arguments:
  CONTROLLER    Bluetooth controller for the simulated pump:
                  (none)        First free nRF devkit that runs Zephyr's hci_uart
                  /dev/ttyACMx  That devkit
                  hciX          This computer's own adapter (powered off first, needs sudo)
                  none          No Bluetooth

Options:
  -f, --forget    Start with empty flash: forgets the paired phone and all settings
  -p, --pristine  Force a pristine rebuild
  -s, --shell     Enable the interactive Zephyr shell (ib commands) in the terminal
  -h, --help      Show this help message

Keys: Up, Down and Enter in the display window. Ctrl+C stops the pump.
Setup of a devkit: see tests/ble_e2e/README.md.
EOF
}

BUILD_DIR="build_native"
FLASH_FILE="${FLASH_FILE:-flash.bin}"
BAUD=1000000

# True if a Bluetooth controller answers an HCI Reset on this serial port.
is_controller() {
    local reply
    fuser -s "$1" 2>/dev/null && return 1
    reply=$(timeout 1 bash -c '
        stty -F "$1" "$2" raw -echo crtscts && exec 3<>"$1" &&
        printf "\x01\x03\x0c\x00" >&3 && head -c 7 <&3 | od -An -tx1' _ "$1" "$BAUD" 2>/dev/null) || true
    [ "${reply//[[:space:]]/}" = "040e0401030c00" ]
}

find_devkit() {
    local port
    for port in /dev/serial/by-id/usb-SEGGER_J-Link_*; do
        if [ -e "$port" ] && is_controller "$port"; then
            readlink -f "$port"
            return 0
        fi
    done
    return 1
}

controller=""
pristine=false
forget=false
shell=false

while [ $# -gt 0 ]; do
    case "$1" in
        -f|--forget)
            forget=true
            ;;
        -p|--pristine)
            pristine=true
            ;;
        -s|--shell)
            shell=true
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        -*)
            echo "Error: unknown option '$1'" >&2
            usage >&2
            exit 1
            ;;
        *)
            controller="$1"
            ;;
    esac
    shift
done

if [ -z "$controller" ]; then
    if ! controller=$(find_devkit); then
        echo "Error: no free devkit running hci_uart found. Connect one, press its reset button, or name a controller." >&2
        exit 1
    fi
elif [[ "$controller" == /dev/* ]] && ! is_controller "$controller"; then
    echo "Error: no Bluetooth controller answers on '$controller' (in use, wrong port, or not running hci_uart)." >&2
    exit 1
fi

overlay="boards/native_sim.conf"
if [ "$shell" = true ]; then
    BUILD_DIR="build_native_shell"
    overlay="boards/native_sim.conf;shell.conf"
fi

if [ "$pristine" = true ] || [ ! -f "$BUILD_DIR/build.ninja" ]; then
    west build -d "$BUILD_DIR" -p always -b native_sim/native/64 app -- -DOVERLAY_CONFIG="$overlay"
else
    west build -d "$BUILD_DIR"
fi

run=("./$BUILD_DIR/zephyr/zephyr.exe" "-flash=$FLASH_FILE" "-display_zoom_pct=200")
if [ "$shell" = true ]; then
    run+=("-uart_stdinout")
fi
if [ "$forget" = true ]; then
    run+=("-flash_erase")
fi

bridge_dir=""
bridge_pid=""
sim_pid=""

cleanup() {
    trap - EXIT INT TERM
    if [ -n "$sim_pid" ] && kill -TERM "$sim_pid" 2>/dev/null; then
        # The simulator can hang while stopping, so do not wait for it for long.
        sleep 0.5
        kill -KILL "$sim_pid" 2>/dev/null || true
    fi
    [ -z "$bridge_pid" ] || kill "$bridge_pid" 2>/dev/null || true
    [ -z "$bridge_dir" ] || rm -rf "$bridge_dir"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# In the background by default so Ctrl+C reaches this script even if the simulator hangs.
# With --shell, keep stdin attached in the foreground so the Zephyr shell is interactive.
run_sim() {
    if [ "$shell" = true ]; then
        "${run[@]}" "$@"
        return $?
    fi
    "${run[@]}" "$@" &
    sim_pid=$!
    # When its window is closed, the simulator can hang half-stopped: state Z, but with threads left (l).
    # "wait" would then never return, so only use it for the exit status once all threads are gone.
    local state hung=0
    while state=$(ps -o stat= -p "$sim_pid") && [ "$hung" -lt 3 ]; do
        case "$state" in
            Z*l*) hung=$((hung + 1)) ;;
            Z*) break ;;
        esac
        sleep 0.5
    done
    if [ "$hung" -ge 3 ]; then
        return 0
    fi
    wait "$sim_pid"
}

echo "Bluetooth controller: $controller"
case "$controller" in
    none)
        run_sim
        ;;
    hci*)
        bluetoothctl power off
        sudo "${run[@]}" "-bt-dev=$controller"
        ;;
    /dev/*)
        # The simulator cannot open a serial port itself, so socat passes the HCI traffic on.
        bridge_dir=$(mktemp -d)
        socat "UNIX-LISTEN:$bridge_dir/hci" "FILE:$controller,b$BAUD,raw,echo=0,crtscts=1" &
        bridge_pid=$!
        for _ in {1..50}; do
            [ -S "$bridge_dir/hci" ] && break
            sleep 0.1
        done
        run_sim "-bt-dev=$bridge_dir/hci"
        ;;
    *)
        echo "Error: unknown controller '$controller'" >&2
        exit 1
        ;;
esac
