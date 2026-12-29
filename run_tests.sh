#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"
REPO_ROOT="$(pwd -P)"

# Run unit tests locally on native_sim/native/64 with ccache enabled.

usage() {
    cat <<'EOF'
Usage: ./run_tests.sh [OPTIONS] [MODULE]

Fast incremental loop for a single module (default when MODULE is given):
  ./run_tests.sh pump
  ./run_tests.sh -f '*Bolus*' pump
  ./run_tests.sh utils/local_time

Full or per-module Twister runs (all testcase.yaml scenarios, with ccache):
  ./run_tests.sh                       # all suites via Twister (no coverage)
  ./run_tests.sh --coverage            # all suites with gcovr coverage (matches CI)
  ./run_tests.sh --twister dfu         # all Twister scenarios for tests/lib/dfu

Options:
  -f, --filter PAT  Filter GTest cases via GTEST_FILTER (incremental mode only)
  -t, --twister     Run through Twister instead of incremental west build
  -c, --coverage    Enable gcovr coverage report (implies --twister)
  -p, --pristine    Force a pristine rebuild (incremental mode only)
  -h, --help        Show this help message
EOF
}

if ! command -v west >/dev/null 2>&1 && [ -x "$REPO_ROOT/../.venv/bin/west" ]; then
    export PATH="$REPO_ROOT/../.venv/bin:$PATH"
fi

use_twister=false
coverage=false
pristine=false
filter=""
module=""

while [ $# -gt 0 ]; do
    case "$1" in
        -f|--filter)
            if [ $# -lt 2 ]; then
                echo "Error: '$1' requires a GTest filter pattern" >&2
                exit 1
            fi
            filter="$2"
            shift
            ;;
        -t|--twister)
            use_twister=true
            ;;
        -c|--coverage)
            coverage=true
            use_twister=true
            ;;
        -p|--pristine)
            pristine=true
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
            if [ -n "$module" ]; then
                echo "Error: unexpected argument '$1'" >&2
                usage >&2
                exit 1
            fi
            module="$1"
            ;;
    esac
    shift
done

# Detect sibling git worktrees so Zephyr loads this worktree instead of ../insuBox.
worktree_modules=""
west_topdir="$(west topdir 2>/dev/null || true)"
if [ -n "$west_topdir" ] && [ "$REPO_ROOT" != "$west_topdir/insuBox" ]; then
    lvgl_dir="$west_topdir/modules/lib/gui/lvgl"
    if [ -d "$lvgl_dir" ]; then
        worktree_modules="$REPO_ROOT;$lvgl_dir"
    else
        worktree_modules="$REPO_ROOT"
    fi
fi

resolve_test_dir() {
    local input="${1%/}"
    if [ -f "$input/CMakeLists.txt" ]; then
        echo "$input"
        return 0
    fi
    if [ -f "tests/lib/$input/CMakeLists.txt" ]; then
        echo "tests/lib/$input"
        return 0
    fi
    echo "Error: unknown test module '$1'. Available modules:" >&2
    find tests/lib -name testcase.yaml -printf '  %h\n' | sed 's|^tests/lib/||' | sort >&2
    return 1
}

if [ -z "$module" ] || [ "$use_twister" = true ]; then
    if [ -n "$filter" ]; then
        echo "Error: --filter is only supported in single-module incremental mode" >&2
        exit 1
    fi
    target="tests"
    if [ -n "$module" ]; then
        target="$(resolve_test_dir "$module")"
    fi
    twister_args=(
        -T "$target"
        -p native_sim/native/64
        --clobber-output
        -x=USE_CCACHE=1
    )
    if [ -n "$worktree_modules" ]; then
        twister_args+=(-x="ZEPHYR_MODULES=$worktree_modules")
    fi
    if [ "$coverage" = true ]; then
        twister_args+=(--coverage --coverage-tool gcovr --coverage-basedir .)
    fi
    exec west twister "${twister_args[@]}"
fi

test_dir="$(resolve_test_dir "$module")"
slug="${test_dir#tests/lib/}"
slug="${slug//\//_}"
build_dir="build_tst_${slug}"

if [ "$pristine" = true ] || [ ! -f "$build_dir/build.ninja" ]; then
    cmake_args=(-DUSE_CCACHE=1)
    if [ -n "$worktree_modules" ]; then
        cmake_args+=(-D"ZEPHYR_MODULES=$worktree_modules")
    fi
    west build -d "$build_dir" -p always -b native_sim/native/64 "$test_dir" -- "${cmake_args[@]}"
else
    west build -d "$build_dir"
fi

xml_report="$build_dir/.gtest_report.$$.xml"
rm -f "$xml_report"
trap 'rm -f "$xml_report"' EXIT

sim_env=("GTEST_OUTPUT=xml:$xml_report")
if [ -n "$filter" ]; then
    sim_env+=("GTEST_FILTER=$filter")
fi

sim_rc=0
env "${sim_env[@]}" "./$build_dir/zephyr/zephyr.exe" || sim_rc=$?
if [ "$sim_rc" -ne 0 ]; then
    exit "$sim_rc"
fi

python3 - "$xml_report" <<'PY'
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

report = Path(sys.argv[1])
if not report.is_file() or report.stat().st_size == 0:
    print("Error: missing or empty GTest XML report (simulator may have exited early)", file=sys.stderr)
    sys.exit(1)

try:
    root = ET.parse(report).getroot()
except ET.ParseError as exc:
    print(f"Error: malformed GTest XML report: {exc}", file=sys.stderr)
    sys.exit(1)

tests = int(root.attrib.get("tests", "0"))
failures = int(root.attrib.get("failures", "0"))
errors = int(root.attrib.get("errors", "0"))

if tests <= 0:
    print("Error: 0 GTest cases executed (check --filter pattern)", file=sys.stderr)
    sys.exit(1)
if failures > 0 or errors > 0:
    print(f"Error: GTest reported {failures} failure(s) and {errors} error(s) out of {tests} test(s)", file=sys.stderr)
    sys.exit(1)
PY
