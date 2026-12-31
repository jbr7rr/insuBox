"""Fixtures, result recording and inventory checks for the BLE conformance suite."""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parents[1]))

from ble_common import fixtures as ble_fixtures  # noqa: E402
from ble_common.fixtures import link, new_phone, pump  # noqa: E402
from mapping import load_inventory, validate_results  # noqa: E402
from recording import (  # noqa: E402
    detect_filtered,
    item_steps,
    mark_item_steps,
    reset_steps,
    write_report,
)

_ROOT = Path(__file__).parent
_REPORTS: dict[str, dict] = {}
_IS_WORKER = False


def pytest_addoption(parser):
    ble_fixtures.pytest_addoption(parser)
    parser.addoption(
        "--conformance-report",
        help="write the machine-readable conformance result JSON to this path",
    )
    parser.addoption(
        "--target",
        help="target name from applicability.yaml (default: native_sim, or hardware with --pump-port)",
    )


def pytest_configure(config):
    global _IS_WORKER
    ble_fixtures.pytest_configure(config)
    _IS_WORKER = hasattr(config, "workerinput")
    config._conformance_filtered = detect_filtered(list(config.invocation_params.args))
    _REPORTS.clear()


def pytest_collection_modifyitems(config, items):
    ble_fixtures.pytest_collection_modifyitems(config, items)


def _marker(item):
    markers = list(item.iter_markers("tc"))
    if len(markers) != 1:
        return None
    marker = markers[0]
    if len(marker.args) not in (1, 2) or not isinstance(marker.args[0], str) or not marker.args[0]:
        return None
    variant = marker.kwargs.get("variant", marker.args[1] if len(marker.args) == 2 else "default")
    if not isinstance(variant, str) or not variant:
        return None
    return marker.args[0], variant


def _target(config):
    explicit = config.getoption("--target")
    if explicit:
        return explicit
    return "hardware" if config.getoption("--pump-port") else "native_sim"


def pytest_runtest_setup(item):
    mark_item_steps(item)


def pytest_runtest_teardown(item):
    reset_steps()


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    report = outcome.get_result()
    marker = _marker(item)
    if marker is None:
        return
    tc, variant = marker
    report.user_properties.append(
        (
            "conformance",
            {
                "case": tc,
                "variant": variant,
                "steps": item_steps(item),
                "outcome": report.outcome,
                "phase": report.when,
                "longrepr": str(report.longrepr)[:4000] if report.failed else "",
            },
        )
    )


def pytest_runtest_logreport(report):
    if _IS_WORKER:
        return
    data = None
    for key, value in report.user_properties:
        if key == "conformance":
            data = value
            break
    if data is None:
        return
    entry = _REPORTS.setdefault(
        report.nodeid,
        {
            "nodeid": report.nodeid,
            "case": data["case"],
            "variant": data["variant"],
            "steps": [],
        },
    )
    if data.get("steps"):
        entry["steps"] = list(data["steps"])
    phase = data.get("phase", report.when)
    if phase == "setup":
        entry["setup"] = report.outcome
        if report.failed:
            entry["stage"] = "setup"
            entry["message"] = data.get("longrepr", "")
    elif phase == "call":
        entry["call"] = report.outcome
        if report.failed:
            entry["stage"] = "call"
            entry["message"] = data.get("longrepr", "")
    elif phase == "teardown" and report.failed:
        entry["stage"] = "teardown"
        entry["message"] = data.get("longrepr", "")


def _final_outcome(entry):
    if entry.get("setup") == "failed" or entry.get("stage") == "teardown":
        return "error"
    if entry.get("setup") == "skipped":
        return "skipped"
    if entry.get("call") == "failed":
        return "failed"
    if entry.get("call") == "skipped":
        return "skipped"
    if entry.get("call") == "passed":
        return "passed"
    return "error"


def pytest_sessionfinish(session, exitstatus):
    if _IS_WORKER:
        return
    config = session.config
    results = []
    for nodeid in sorted(_REPORTS):
        entry = _REPORTS[nodeid]
        result = {
            "nodeid": nodeid,
            "case": entry["case"],
            "variant": entry["variant"],
            "outcome": _final_outcome(entry),
            "steps": entry.get("steps", []),
        }
        if entry.get("stage"):
            result["stage"] = entry["stage"]
        if entry.get("message"):
            result["message"] = entry["message"]
        results.append(result)
    applicability, cases_doc, deviations_doc = load_inventory(_ROOT)
    payload = {
        "schema": 1,
        "target": _target(config),
        "filtered": bool(getattr(config, "_conformance_filtered", False)),
        "results": results,
    }
    result_check = validate_results(applicability, cases_doc, deviations_doc, payload)
    payload["summary"] = result_check["summary"]
    payload["validation_errors"] = result_check["errors"]
    if config.getoption("--conformance-report"):
        write_report(config.getoption("--conformance-report"), payload)
    summary = result_check["summary"]
    terminal = config.pluginmanager.get_plugin("terminalreporter")
    if terminal is not None:
        terminal.write_line(
            f"conformance summary: target={summary['target']} pending={summary['pending']} "
            f"not_applicable={summary['not_applicable']} known_deviations={summary['known_deviations']} "
            f"full_coverage={summary['full_coverage']}"
        )
        for error in result_check["errors"]:
            terminal.write_line(f"conformance error: {error}")
    if result_check["errors"]:
        session.exitstatus = pytest.ExitCode.TESTS_FAILED
