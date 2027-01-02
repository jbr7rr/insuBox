"""Fixtures, result recording and inventory checks for the BLE conformance suite."""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parents[1]))

from ble_common import fixtures as ble_fixtures  # noqa: E402
from ble_common.fixtures import link, new_phone, pump  # noqa: E402
from mapping import (  # noqa: E402
    load_inventory,
    matching_reviewed_deviation,
    resolve_target,
    validate_results,
)
from recording import (  # noqa: E402
    detect_filtered,
    item_steps,
    mark_item_steps,
    reset_steps,
    write_report,
)

_ROOT = Path(__file__).parent
_REPO_ROOT = Path(__file__).parents[2]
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
    _REPORTS.clear()
    applicability, cases_doc, deviations_doc = load_inventory(_ROOT)
    target, errors = resolve_target(
        applicability,
        config.getoption("--target"),
        bool(config.getoption("--pump-port")),
        bool(config.getoption("--phone-hci")),
        bool(config.getoption("--virtual-pump")),
    )
    if errors:
        raise pytest.UsageError("; ".join(errors))
    config._conformance_inventory = (applicability, cases_doc, deviations_doc)
    config._conformance_target = target
    config._conformance_filtered = detect_filtered(list(config.invocation_params.args))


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
    target = getattr(config, "_conformance_target", None)
    if target:
        return target
    explicit = config.getoption("--target")
    if explicit:
        return explicit
    if config.getoption("--pump-port"):
        return "hardware_virtual" if config.getoption("--virtual-pump") else "hardware"
    return "native_sim"


def pytest_runtest_setup(item):
    mark_item_steps(item)


def pytest_runtest_teardown(item):
    reset_steps()


def _exception_details(call):
    excinfo = call.excinfo
    if excinfo is None:
        return "", "", ""
    exception_type = getattr(excinfo.type, "__name__", str(excinfo.type))
    message = str(excinfo.value)
    location = ""
    traceback = getattr(excinfo, "traceback", None)
    if traceback:
        last = traceback[-1]
        path = getattr(last, "path", None)
        if path is None:
            path = getattr(getattr(getattr(last, "frame", None), "code", None), "path", None)
        lineno = getattr(last, "lineno", None)
        if isinstance(lineno, int):
            lineno += 1
        if path is not None:
            path_obj = Path(path)
            try:
                relative = path_obj.resolve().relative_to(_REPO_ROOT.resolve()).as_posix()
            except ValueError:
                relative = path_obj.as_posix()
            location = f"{relative}:{lineno}"
    return exception_type, message, location


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item, call):
    outcome = yield
    report = outcome.get_result()
    marker = _marker(item)
    if marker is None:
        return
    tc, variant = marker
    raw_outcome = report.outcome
    exception_type = ""
    message = ""
    location = ""
    skip_reason = ""
    if report.failed:
        exception_type, message, location = _exception_details(call)
    if report.skipped:
        longrepr = report.longrepr
        if isinstance(longrepr, tuple) and len(longrepr) >= 3:
            skip_reason = str(longrepr[2])
        elif longrepr is not None:
            skip_reason = str(longrepr)
        if skip_reason.startswith("Skipped: "):
            skip_reason = skip_reason[len("Skipped: ") :]
    data = {
        "case": tc,
        "variant": variant,
        "steps": item_steps(item),
        "outcome": raw_outcome,
        "phase": report.when,
        "exception_type": exception_type,
        "message": message,
        "location": location,
        "skip_reason": skip_reason,
    }
    if report.when == "call" and raw_outcome == "failed":
        _, _, deviations_doc = getattr(item.config, "_conformance_inventory", (None, None, None))
        if deviations_doc is not None:
            deviation = matching_reviewed_deviation(
                deviations_doc.get("deviations", []),
                tc,
                variant,
                _target(item.config),
                raw_outcome,
                "call",
                exception_type,
                message,
                location,
                item_steps(item),
            )
            if deviation is not None:
                data["classification"] = "known_deviation"
                data["issue"] = deviation["issue"]
                report.outcome = "skipped"
                report.wasxfail = f"known deviation ({deviation['issue']}): {message}"
    report.user_properties.append(("conformance", data))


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
    if data.get("skip_reason"):
        entry["skip_reason"] = data["skip_reason"]
    phase = data.get("phase", report.when)
    raw_outcome = data.get("outcome", report.outcome)
    if phase == "setup":
        entry["setup"] = raw_outcome
        if raw_outcome == "failed":
            entry["stage"] = "setup"
            entry["message"] = data.get("message", "")
            entry["exception_type"] = data.get("exception_type", "")
            entry["location"] = data.get("location", "")
    elif phase == "call":
        entry["call"] = raw_outcome
        if data.get("classification"):
            entry["classification"] = data["classification"]
            entry["issue"] = data.get("issue", "")
        if raw_outcome == "failed":
            entry["stage"] = "call"
            entry["message"] = data.get("message", "")
            entry["exception_type"] = data.get("exception_type", "")
            entry["location"] = data.get("location", "")
    elif phase == "teardown" and raw_outcome == "failed":
        entry["stage"] = "teardown"
        entry["message"] = data.get("message", "")
        entry["exception_type"] = data.get("exception_type", "")
        entry["location"] = data.get("location", "")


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
        if entry.get("exception_type"):
            result["exception_type"] = entry["exception_type"]
        if entry.get("location"):
            result["location"] = entry["location"]
        if entry.get("classification"):
            result["classification"] = entry["classification"]
        if entry.get("skip_reason"):
            result["skip_reason"] = entry["skip_reason"]
        results.append(result)
    inventory = getattr(config, "_conformance_inventory", None)
    applicability, cases_doc, deviations_doc = inventory or load_inventory(_ROOT)
    payload = {
        "schema": 1,
        "target": _target(config),
        "filtered": bool(getattr(config, "_conformance_filtered", False)),
        "fresh_flash": bool(config.getoption("--fresh-flash")),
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
