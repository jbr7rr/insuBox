#!/usr/bin/env python3
"""Verify architectural module boundaries across the InsuBox firmware tree.

Enforces that upper-layer services (HmiService, ControlService, ShellService,
app, etc.) cannot bypass service facades (PumpService, HmiService,
ControlService) by directly including internal device, driver, or lib/ headers.
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from pathlib import Path

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')

# (rule_name, restricted_header_basenames, restricted_path_markers, allowed_path_prefixes)
BOUNDARY_RULES: list[tuple[str, set[str], tuple[str, ...], tuple[str, ...]]] = [
    (
        "pump-internals",
        {
            "IPumpDevice.h",
            "InsuBoxDevice.h",
            "VirtualPumpDevice.h",
            "Motor.h",
            "IStepperDriver.h",
            "IStepTimer.h",
            "Drv8428Driver.h",
            "Drv8426eDriver.h",
            "CounterStepTimer.h",
            "PosSensor.h",
            "IPosSensor.h",
            "PosSensorMath.h",
            "DeliveryLedger.h",
            "SafetySupervisor.h",
            "BasalScheduler.h",
            "IStorage.h",
            "NvsStorage.h",
            "AlarmAudioManager.h",
            "Buzzer.h",
            "Tunes.h",
        },
        ("lib/pump/",),
        ("include/pump/", "lib/pump/", "tests/lib/pump/"),
    ),
    (
        "hmi-internals",
        {
            "IHmiDevice.h",
            "InsuBoxHmiDevice.h",
            "VirtualHmiDevice.h",
        },
        ("lib/hmi/",),
        ("include/hmi/", "lib/hmi/", "tests/lib/hmi/", "tests/lib/hmi_device/"),
    ),
    (
        "control-internals",
        {
            "AnnunciationIds.h",
            "BasalProfileTransfer.h",
            "IdsCommandCodec.h",
            "IdsCommandHandler.h",
            "IdsEnums.h",
            "IdsReadModel.h",
            "InsulinDeliveryDevice.h",
            "bt_bas.h",
            "bt_ids.h",
            "bt_cts.h",
        },
        ("lib/control/",),
        ("include/control/", "lib/control/", "tests/lib/control/"),
    ),
    (
        "power-internals",
        {
            "IPowerDevice.h",
            "InsuBoxPowerDevice.h",
            "VirtualPowerDevice.h",
        },
        ("lib/power/",),
        ("include/power/", "lib/power/", "tests/lib/power/"),
    ),
    (
        "dfu-internals",
        {
            "DfuTransport.h",
        },
        ("lib/dfu/",),
        ("include/dfu/", "lib/dfu/", "tests/lib/dfu/"),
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
                include_target = match.group(1).replace("\\", "/")
                header_name = Path(include_target).name
                for rule_name, restricted_headers, path_markers, allowed_prefixes in BOUNDARY_RULES:
                    if rel_path.startswith(allowed_prefixes):
                        continue
                    matches_name = header_name in restricted_headers
                    matches_path = any(marker in include_target for marker in path_markers)
                    if matches_name or matches_path:
                        violations.append(
                            f"{rel_path}:{line_num}: [{rule_name}] forbidden include '{match.group(1)}' "
                            f"(allowed only under {', '.join(allowed_prefixes)})"
                        )

    return violations


def run_self_tests() -> None:
    """Verify positive and negative boundary cases using temporary synthetic trees."""
    # Allowed include inside owning module
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        valid_file = root / "lib" / "pump" / "PumpService.cpp"
        valid_file.parent.mkdir(parents=True)
        valid_file.write_text('#include <pump/insubox/InsuBoxDevice.h>\n', encoding="utf-8")
        violations = check_repo(root)
        assert not violations, f"Expected no violations for owning module, got {violations}"

    # Forbidden direct driver includes from app/ and sibling services
    negative_cases = [
        ("app/src/main.cpp", '#include "../../lib/pump/insubox/motor/Drv8428Driver.h"\n', "pump-internals"),
        ("app/src/main.cpp", '#include "../../lib/pump/insubox/motor/CounterStepTimer.h"\n', "pump-internals"),
        ("app/src/main.cpp", '#include "../../lib/pump/insubox/motor/FutureMotorDriver.h"\n', "pump-internals"),
        ("lib/hmi/HmiService.cpp", "#include <pump/IPumpDevice.h>\n", "pump-internals"),
        ("lib/shell/ShellService.cpp", '#include "../../lib/pump/insubox/buzzer/Buzzer.h"\n', "pump-internals"),
        ("lib/pump/PumpService.cpp", '#include "../../lib/control/bt_ids/bt_ids.h"\n', "control-internals"),
        ("app/src/main.cpp", "#include <power/IPowerDevice.h>\n", "power-internals"),
        ("lib/hmi/HmiService.cpp", '#include "../../lib/power/insubox/InsuBoxPowerDevice.h"\n', "power-internals"),
    ]
    for rel_file, content, expected_rule in negative_cases:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            target = root / rel_file
            target.parent.mkdir(parents=True)
            target.write_text(content, encoding="utf-8")
            violations = check_repo(root)
            assert len(violations) == 1 and f"[{expected_rule}]" in violations[0], (
                f"Expected single [{expected_rule}] violation for {rel_file} ({content.strip()}), got {violations}"
            )


def main() -> int:
    parser = argparse.ArgumentParser(description="Check InsuBox firmware architecture boundaries.")
    parser.add_argument(
        "--self-test",
        action="store_true",
        help="Run built-in positive and negative unit tests for the boundary checker.",
    )
    args = parser.parse_args()

    if args.self_test:
        run_self_tests()
        print("Architecture boundary self-tests PASSED.")
        return 0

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
