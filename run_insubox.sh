#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

# Build, flash, and monitor the InsuBox Rev Zero board (ESP32-S3)

usage() {
    cat <<'EOF'
Usage: ./run_insubox.sh [OPTIONS] [PORT]

Modes (mutually exclusive):
  (default)     Full hardware build (hw_insubox.conf -> build/)
  --headless    Headless build with shell, no HMI/display (hw_insubox_headless.conf;shell.conf -> build_headless/)
  --shell       Full hardware build with shell enabled (hw_insubox.conf;shell.conf -> build_shell/)

By default the calibration jitter limit is relaxed for the v0.2 bench rig
(adds bench_relax_cal.conf, builds in <build dir>_relax_cal/). BENCH ONLY.

Options:
  -p, --pristine  Force a pristine rebuild
  --strict-cal    Use the normal 20% calibration jitter limit
  -h, --help      Show this help message

Arguments:
  PORT          Serial device path (default: /dev/ttyACM0)
EOF
}

mode="default"
pristine=false
relax_cal=true
port="/dev/ttyACM0"

while [ $# -gt 0 ]; do
    case "$1" in
        --headless)
            mode="headless"
            shift
            ;;
        --shell)
            mode="shell"
            shift
            ;;
        -p|--pristine)
            pristine=true
            shift
            ;;
        --strict-cal)
            relax_cal=false
            shift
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
            port="$1"
            shift
            ;;
    esac
done

case "$mode" in
    default)
        build_dir="build"
        overlay="hw_insubox.conf"
        ;;
    headless)
        build_dir="build_headless"
        overlay="hw_insubox_headless.conf;shell.conf"
        ;;
    shell)
        build_dir="build_shell"
        overlay="hw_insubox.conf;shell.conf"
        ;;
esac

if [ "$relax_cal" = true ]; then
    build_dir="${build_dir}_relax_cal"
    overlay="$overlay;bench_relax_cal.conf"
fi

if [ "$pristine" = true ] || [ ! -f "$build_dir/build.ninja" ]; then
    west build -d "$build_dir" -p always -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="$overlay"
else
    west build -d "$build_dir"
fi

if [ ! -e "$port" ]; then
    echo "Error: serial device '$port' not found." >&2
    exit 1
fi

if [ ! -r "$port" ] || [ ! -w "$port" ]; then
    echo "Error: insufficient permissions for '$port' (add yourself to the 'uucp' group or configure a udev rule)." >&2
    exit 1
fi

ESPTOOL_PORT="$port" west flash -d "$build_dir" --no-rebuild
(cd "$build_dir" && west espressif monitor -p "$port")
