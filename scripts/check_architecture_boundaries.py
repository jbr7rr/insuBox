#!/usr/bin/env python3
"""Verify architectural module boundaries across the InsuBox firmware tree.

Enforces that upper-layer services (HmiService, ControlService, ShellService,
app, etc.) cannot bypass service facades (PumpService, HmiService,
ControlService) by directly including internal device or driver headers.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')

# (rule_name, restricted_header_basenames, allowed_path_prefixes)
BOUNDARY_RULES: list[tuple[str, set[str], tuple[str, ...]]] = [
    (
        "pump-internals",
        {
            "IPumpDevice.h",
            "InsuBoxDevice.h",
            "VirtualPumpDevice.h",
            "Motor.h",
            "IStepperDriver.h",
            "IStepTimer.h",
            "PosSensor.h",
            "IPosSensor.h",
            "PosSensorMath.h",
            "DeliveryLedger.h",
            "SafetySupervisor.h",
            "BasalScheduler.h",
            "IStorage.h",
            "NvsStorage.h",
        },
        ("include/pump/", "lib/pump/", "tests/lib/pump/"),
    ),
    (
        "hmi-internals",
        {
            "IHmiDevice.h",
            "InsuBoxHmiDevice.h",
            "VirtualHmiDevice.h",
        },
        ("include/hmi/", "lib/hmi/", "tests/lib/hmi/"),
    ),
    (
        "control-internals",
        {
            "InsulinDeliveryDevice.h",
        },
        ("include/control/", "lib/control/", "tests/lib/control/"),
    ),
]

SOURCE_DIRS = ("app", "include", "lib", "tests")
SOURCE_EXTS = {".c", ".cpp", ".h", ".hpp"}


def check_repo(repo_root: Path) -> list[str]:
    violations: list[str] = []

    for src_dir in SOURCE_DIRS:
        base = repo_root / src_dir
        if not base.exists():
            continue
        for file_path in sorted(base.rglob("*")):
            if not file_path.is_file() or file_path.suffix not in SOURCE_EXTS:
                continue
            rel_path = file_path.relative_to(repo_root).as_posix()
            try:
                lines = file_path.read_text(encoding="utf-8").splitlines()
            except OSError as exc:
                violations.append(f"{rel_path}: failed to read file: {exc}")
                continue

            for line_num, line in enumerate(lines, start=1):
                match = INCLUDE_RE.match(line)
                if not match:
                    continue
                header_name = Path(match.group(1)).name
                for rule_name, restricted_headers, allowed_prefixes in BOUNDARY_RULES:
                    if header_name in restricted_headers and not rel_path.startswith(allowed_prefixes):
                        violations.append(
                            f"{rel_path}:{line_num}: [{rule_name}] forbidden include '{match.group(1)}' "
                            f"(allowed only under {', '.join(allowed_prefixes)})"
                        )

    return violations


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    violations = check_repo(repo_root)
    if violations:
        print("Architecture boundary check FAILED:", file=sys.stderr)
        for violation in violations:
            print(f"  {violation}", file=sys.stderr)
        return 1

    print("Architecture boundary check PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
