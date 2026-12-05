#!/usr/bin/env bash
set -euo pipefail

# Build, flash, and monitor the InsuBox Rev Zero board (ESP32-S3)

port="${1:-/dev/ttyACM0}"

if [ ! -f "build/build.ninja" ]; then
    west build -p always -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf"
else
    west build
fi

if [ ! -e "$port" ]; then
    echo "Error: serial device '$port' not found." >&2
    exit 1
fi

if [ ! -r "$port" ] || [ ! -w "$port" ]; then
    echo "Error: insufficient permissions for '$port' (add yourself to the 'uucp' group or configure a udev rule)." >&2
    exit 1
fi

ESPTOOL_PORT="$port" west flash --no-rebuild
west espressif monitor -p "$port"
