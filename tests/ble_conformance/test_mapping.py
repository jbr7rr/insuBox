"""Inventory, collection and result-recording checks."""

from __future__ import annotations

import copy
import json
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

from mapping import (
    CollectedCase,
    case_disposition,
    case_variants,
    collected_from_pytest_items,
    load_inventory,
    validate_collection,
    required_ordered_ids,
    resolve_target,
    validate_inventory,
    validate_results,
)
from recording import begin_steps, detect_filtered, record_step, reset_steps

ROOT = Path(__file__).parent
REPO_ROOT = ROOT.parents[1]


@pytest.fixture(scope="module")
def inventory():
    return load_inventory(ROOT)


def minimal_case(case_id="IDS/SEN/RCP/BV-01-C", **overrides):
    case = {
        "id": case_id,
        "revision": "IDS.TS.p1",
        "reference": "§4.6",
        "applicability": "IDS 2/1",
        "disposition": "PASS",
        "variants": ["default"],
    }
    case.update(overrides)
    return case


def minimal_results_docs(case, deviations=None):
    applicability = {
        "schema": 1,
        "revisions": {"IDS": "IDS.TS.p1"},
        "roles": {"IDS": ["SEN"]},
        "targets": {
            "native_sim": {"transport": "virtual"},
            "hardware_v0_3": {"transport": "hardware"},
        },
        "ics": {"IDS": {"IDS 2/1": {"value": True, "sig_reference": "x", "evidence": "x"}}},
    }
    cases_doc = {
        "schema": 1,
        "revisions": {"IDS": "IDS.TS.p1"},
        "cases": [case],
        "exclusions": {},
        "expected_counts": {},
        "expected_dispositions": {},
    }
    deviations_doc = {"schema": 1, "deviations": deviations or []}
    return applicability, cases_doc, deviations_doc


def payload(results, target="native_sim", filtered=False):
    return {"schema": 1, "target": target, "filtered": filtered, "results": results}


def test_actual_inventory_is_valid(inventory):
    applicability, cases_doc, deviations_doc = inventory
    assert validate_inventory(applicability, cases_doc, deviations_doc) == []
    assert cases_doc["expected_counts"]["total"] == 414


def test_actual_collection_matches_inventory(request, inventory):
    applicability, cases_doc, deviations_doc = inventory
    collected, marker_errors = collected_from_pytest_items(request.session.items)
    assert marker_errors == []
    filtered = bool(getattr(request.config, "_conformance_filtered", False))
    assert validate_collection(cases_doc, collected, check_completeness=not filtered) == []


def test_command_error_pattern_variants_require_complete_collection(inventory):
    _, cases_doc, _ = inventory
    cases = {case["id"]: case for case in cases_doc["cases"]}
    expected = {
        "IDS/SEN/CCPE/BI-02-C": ["pattern_1_rfu", "pattern_2_undetermined"],
        "IDS/SEN/CCPE/BI-03-C": [
            "pattern_1_template_number_out_of_range",
            "pattern_2_first_index_zero",
            "pattern_3_first_index_above_max",
            "pattern_4_block_count_above_max",
        ],
        "IDS/SEN/CCPE/BI-05-C": ["different_template", "repeated_first_index", "first_index_two"],
        "IDS/SEN/CCPE/BI-06-C": [
            "pattern_1_total_below_24h",
            "pattern_2_total_above_24h",
            "pattern_3_gap_with_24h_total",
        ],
    }
    for case_id, variants in expected.items():
        assert case_variants(cases[case_id]) == variants
        case_doc = {"cases": [copy.deepcopy(cases[case_id])]}
        collected = [
            CollectedCase(case_id, variant, "suite.test_fn", f"node[{variant}]")
            for variant in variants[:-1]
        ]
        errors = validate_collection(case_doc, collected)
        assert errors == [f"{case_id}: missing required variants ['{variants[-1]}']"]


def test_inventory_rejects_missing_case(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    removed = cases_doc["cases"].pop()
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("expected 414 cases" in error for error in errors), removed["id"]


def test_inventory_rejects_duplicate_id(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    cases_doc["cases"].append(copy.deepcopy(cases_doc["cases"][0]))
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("duplicate case id" in error for error in errors)


def test_inventory_rejects_conflicting_disposition(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(c for c in cases_doc["cases"] if c["disposition"] == "NOT_APPLICABLE")
    case["disposition"] = "PENDING"
    case.pop("exclusion", None)
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("applicability is false but disposition is PENDING" in error for error in errors)


def test_inventory_rejects_unexplained_exclusion(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(c for c in cases_doc["cases"] if c["disposition"] == "NOT_APPLICABLE")
    case.pop("exclusion")
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("NOT_APPLICABLE needs a defined exclusion reason" in error for error in errors)


def test_inventory_rejects_missing_ics_choice(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    del applicability["ics"]["IDS"]["IDS 2/1"]
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("missing ICS choices for IDS 2/1" in error for error in errors)


def test_assumed_ics_allows_execution_but_keeps_coverage_open():
    case = minimal_case(disposition="PASS")
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    applicability["ics"]["IDS"]["IDS 2/1"] = {
        "value": "pending",
        "assumed": True,
        "sig_reference": "x",
        "evidence": "assumed",
    }
    applicability["ixit"] = {"pending": ["IDS 2/1 assumed"]}
    cases_doc["expected_counts"] = {"total": 1, "suites": {"IDS": 1}, "groups": {"IDS/SEN/RCP": 1}}
    cases_doc["expected_dispositions"] = {"PASS": 1}
    assert validate_inventory(applicability, cases_doc, deviations_doc) == []
    result = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload([{"case": case["id"], "variant": "default", "outcome": "passed", "steps": []}]),
    )
    assert result["errors"] == []
    assert result["summary"]["assumed_ics"] == ["IDS 2/1"]
    assert result["summary"]["full_coverage"] is False

    applicability["ixit"]["pending"] = []
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("assumed ICS choice IDS 2/1 must be listed in ixit.pending" in error for error in errors)


def test_inventory_accepts_pending_applicability_as_pending(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert not any("IDS 4/" in error or "IDS 8/" in error for error in errors)


def test_inventory_rejects_bad_deviation(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    deviations_doc["deviations"].append(
        {
            "tc": "IDS/UNKNOWN/BV-01-C",
            "variant": "default",
            "target": "native_sim",
            "expected_verdict": "KNOWN_DEVIATION",
            "observed": "wrong value",
            "issue": "issue link",
            "rationale": "reviewed",
            "review_status": "reviewed",
            "match": "[",
            "location": "tests/ble_conformance/test_x.py:1",
        }
    )
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("unknown test case" in error for error in errors)
    assert any("invalid match regex" in error for error in errors)


def test_collection_accepts_parameterized_variants():
    case = minimal_case(disposition="PASS", variants=["a", "b"])
    cases_doc = {"cases": [case]}
    collected = [
        CollectedCase(case["id"], "a", "suite.test_fn", "node[a]"),
        CollectedCase(case["id"], "b", "suite.test_fn", "node[b]"),
    ]
    assert validate_collection(cases_doc, collected) == []


def test_collection_rejects_missing_and_extra_variants():
    case = minimal_case(disposition="PASS", variants=["a", "b"])
    cases_doc = {"cases": [case]}
    collected = [CollectedCase(case["id"], "a", "suite.test_fn", "node[a]")]
    errors = validate_collection(cases_doc, collected)
    assert any("missing required variants ['b']" in error for error in errors)

    collected.append(CollectedCase(case["id"], "c", "suite.test_fn", "node[c]"))
    errors = validate_collection(cases_doc, collected)
    assert any("extra variants ['c']" in error for error in errors)


def test_collection_rejects_duplicate_owner_and_variant():
    case = minimal_case(disposition="PASS", variants=["a", "b"])
    cases_doc = {"cases": [case]}
    duplicate = [
        CollectedCase(case["id"], "a", "suite.test_fn", "node1"),
        CollectedCase(case["id"], "a", "suite.test_fn", "node2"),
        CollectedCase(case["id"], "b", "suite.test_fn", "node3"),
    ]
    errors = validate_collection(cases_doc, duplicate)
    assert any("duplicate owner/variant" in error for error in errors)

    two_functions = [
        CollectedCase(case["id"], "a", "suite.test_one", "node1"),
        CollectedCase(case["id"], "b", "suite.test_two", "node2"),
    ]
    errors = validate_collection(cases_doc, two_functions)
    assert any("multiple owning functions" in error for error in errors)


def test_collection_rejects_unknown_and_conflicting_cases():
    na_case = minimal_case(disposition="NOT_APPLICABLE")
    pending_case = minimal_case("IDS/SEN/RCP/BV-02-C", disposition="PENDING")
    cases_doc = {"cases": [na_case, pending_case]}
    collected = [
        CollectedCase("IDS/SEN/RCP/BV-99-C", "default", "suite.test_unknown"),
        CollectedCase(na_case["id"], "default", "suite.test_na"),
        CollectedCase(pending_case["id"], "default", "suite.test_pending"),
    ]
    errors = validate_collection(cases_doc, collected)
    assert any("unknown test case id" in error for error in errors)
    assert any("conflicts with NOT_APPLICABLE" in error for error in errors)
    assert any("conflicts with PENDING" in error for error in errors)


def test_baseline_results_are_pending_not_complete():
    pending_case = minimal_case(disposition="PENDING")
    na_case = minimal_case(
        "IDS/SEN/RCP/BV-02-C",
        disposition="NOT_APPLICABLE",
        exclusion="test_reason",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(pending_case)
    cases_doc["cases"].append(na_case)
    cases_doc["exclusions"] = {"test_reason": "test reason"}
    result = validate_results(applicability, cases_doc, deviations_doc, payload([]))
    assert result["errors"] == []
    assert result["summary"]["pending"] == 1
    assert result["summary"]["not_applicable"] == 1
    assert result["summary"]["full_coverage"] is False


def test_filtered_run_never_publishes_full_coverage():
    case = minimal_case(disposition="PASS")
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    result = validate_results(
        applicability, cases_doc, deviations_doc, payload([], filtered=True)
    )
    assert result["errors"] == []
    assert result["summary"]["missing_results"] == 1
    assert result["full_coverage"] is False


@pytest.mark.parametrize("outcome", ["failed", "error", "skipped"])
def test_results_reject_unexpected_failure_error_or_skip(outcome):
    case = minimal_case(disposition="PASS")
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    result = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": outcome,
                    "stage": "call",
                    "message": "bad",
                    "steps": [],
                }
            ]
        ),
    )
    assert result["errors"]
    assert result["summary"]["full_coverage"] is False


def test_results_missing_required_result():
    case = minimal_case(disposition="PASS")
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    result = validate_results(
        applicability, cases_doc, deviations_doc, payload([])
    )
    assert any("missing test result" in error for error in result["errors"])
    assert result["summary"]["full_coverage"] is False


def test_known_deviation_matching_and_unexpected_pass():
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = {
        "tc": case["id"],
        "variant": "default",
        "target": "native_sim",
        "expected_verdict": "KNOWN_DEVIATION",
        "observed": "current time write returns 0xff",
        "issue": "issue link",
        "rationale": "reviewed deviation",
        "review_status": "reviewed",
        "match": "wrong error code 0xff",
        "location": r"tests/ble_conformance/test_x\.py:12$",
    }
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])

    matched = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert matched["errors"] == []
    assert matched["summary"]["known_deviations"] == 1
    assert matched["summary"]["full_coverage"] is False

    unexpected_pass = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("unexpected pass of declared deviation" in error for error in unexpected_pass["errors"])

    unrelated = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "something else",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("does not match declared deviation" in error for error in unrelated["errors"])

    fixture_error = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "error",
                    "stage": "setup",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("does not mask error at setup stage" in error for error in fixture_error["errors"])


def test_ordered_loop_coverage_must_match_recorded_steps():
    case = minimal_case(disposition="PASS", ordered=["one", "two"])
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    good = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": ["one", "two"],
                }
            ]
        ),
    )
    assert good["errors"] == []
    assert good["summary"]["full_coverage"] is True

    bad = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": ["two", "one"],
                }
            ]
        ),
    )
    assert any("ordered coverage mismatch" in error for error in bad["errors"])
    assert bad["summary"]["unexecuted_steps"] > 0
    assert bad["summary"]["full_coverage"] is False


def test_record_step_outside_test_is_rejected():
    steps: list[str] = []
    begin_steps(steps)
    record_step("first")
    record_step("second")
    assert steps == ["first", "second"]
    reset_steps()
    with pytest.raises(RuntimeError):
        record_step("third")


def test_detect_filtered_options():
    assert detect_filtered(["tests/ble_conformance", "-n", "4"]) is False
    assert detect_filtered(["tests/ble_conformance", "-k", "ids"]) is True
    assert detect_filtered(["tests/ble_conformance/test_dis.py"]) is True
    assert detect_filtered(["tests/ble_conformance", "-n", "4", "--lf"]) is True


def test_variant_and_ordered_metadata_in_actual_inventory(inventory):
    _, cases_doc, _ = inventory
    cases = {case["id"]: case for case in cases_doc["cases"]}
    for case_id in ("IDS/SEN/RAN/BV-01-C", "IDS/SEN/RAR/BV-01-C"):
        variants = cases[case_id]["variants"]
        assert len(variants) == 18
        assert len({variant["id"] for variant in variants}) == 18
        assert all(variant["support"] in {"supported", "not_supported", "pending"} for variant in variants)
    hde = cases["IDS/SEN/HDE/BV-02-C"]
    assert len(hde["ordered"]) == 26
    assert len({step["id"] for step in hde["ordered"]}) == 26
    assert all(step["support"] in {"supported", "not_supported", "pending"} for step in hde["ordered"])


def test_inventory_rejects_invalid_variant_support(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(c for c in cases_doc["cases"] if c["id"] == "IDS/SEN/RAN/BV-01-C")
    case["variants"][0]["support"] = "maybe"
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("invalid support" in error for error in errors)


def test_deviation_requires_assertion_exception_and_location():
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = {
        "tc": case["id"],
        "variant": "default",
        "target": "native_sim",
        "expected_verdict": "KNOWN_DEVIATION",
        "observed": "mismatch",
        "issue": "issue link",
        "rationale": "reviewed",
        "review_status": "reviewed",
        "match": "bad value",
        "location": r"tests/ble_conformance/test_x\.py:12$",
    }
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])
    wrong_type = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "RuntimeError",
                    "message": "bad value",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("AssertionError failure type" in error for error in wrong_type["errors"])
    wrong_location = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "bad value",
                    "location": "tests/ble_conformance/test_other.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("failure location does not match" in error for error in wrong_location["errors"])


@pytest.mark.parametrize(
    ("explicit", "pump", "phone", "virtual_pump", "target", "fragment"),
    [
        (None, False, False, False, "native_sim", None),
        ("native_sim", False, False, False, "native_sim", None),
        ("hardware_v0_3", False, False, False, "hardware_v0_3", "needs --pump-port"),
        ("native_sim", True, True, False, "native_sim", "is virtual"),
        ("hardware", True, True, False, "hardware", None),
        (None, True, True, True, "hardware_virtual", None),
        ("hardware_virtual", True, True, True, "hardware_virtual", None),
        ("hardware_virtual", True, True, False, "hardware_virtual", "requires --virtual-pump"),
        ("hardware", True, True, True, "hardware", "cannot use --virtual-pump"),
        ("hardware_v0_3", True, True, True, "hardware_v0_3", "cannot use --virtual-pump"),
        ("unknown", False, False, False, "unknown", "unknown conformance target"),
    ],
)
def test_resolve_target_rejects_transport_mismatch(inventory, explicit, pump, phone, virtual_pump, target, fragment):
    applicability, _, _ = inventory
    resolved, errors = resolve_target(applicability, explicit, pump, phone, virtual_pump)
    assert resolved == target
    if fragment is None:
        assert errors == []
    else:
        assert any(fragment in error for error in errors)


def test_hardware_virtual_does_not_inherit_hardware_blocks(inventory):
    _, cases_doc, _ = inventory
    by_id = {case["id"]: case for case in cases_doc["cases"]}
    assert case_disposition(by_id["BAS/SR/CON/BV-01-C"], "hardware") == "BLOCKED"
    assert case_disposition(by_id["BAS/SR/CON/BV-01-C"], "hardware_v0_3") == "BLOCKED"
    assert case_disposition(by_id["BAS/SR/CON/BV-01-C"], "hardware_virtual") == "PASS"
    assert case_disposition(by_id["IDP/SEN/IDSA/BV-02-C"], "native_sim") == "BLOCKED"
    assert case_disposition(by_id["IDP/SEN/IDSA/BV-02-C"], "hardware_virtual") == "PASS"
    assert case_disposition(by_id["IDS/SEN/HDE/BV-02-C"], "hardware_virtual") == "BLOCKED"


def test_serial_pump_virtual_backend_fails_closed():
    import asyncio
    from unittest.mock import MagicMock, patch

    from ble_common.pump import SerialPump

    async def _run(responses):
        fake_serial = MagicMock()
        fake_serial.in_waiting = 0
        fake_serial.read.return_value = b""
        with patch("ble_common.pump.serial.Serial", return_value=fake_serial):
            pump = SerialPump("/dev/null", virtual_pump=True)
        sent = []

        async def _fake_write(data):
            cmd = data.decode().strip()
            sent.append(cmd)
            for line in responses.get(cmd, []):
                pump._on_line(line.encode())

        pump._write = _fake_write
        try:
            await pump.start()
        finally:
            await pump.stop()
        return sent

    # Virtual backend succeeds and proceeds to bt cancel / forget
    sent = asyncio.run(
        _run(
            {
                "ib status": ["Pump backend: virtual"],
                "ib bt cancel": ["Dispatched BtPairingModeRequest"],
                "ib bt forget": ["Advertising off"],
            }
        )
    )
    assert sent == ["ib status", "ib bt cancel", "ib bt forget"]

    # Hardware backend fails closed before any bt commands
    with pytest.raises(RuntimeError, match="reported backend 'hardware'"):
        asyncio.run(_run({"ib status": ["Pump backend: hardware"]}))

    # Missing backend line fails closed
    with pytest.raises(RuntimeError, match="Pump backend: virtual"):
        asyncio.run(_run({"ib status": ["Pump status: none"]}))


def test_hardware_virtual_hde_bv02_report_outcomes(inventory):
    applicability, cases_doc, deviations_doc = inventory
    hde = next(case for case in cases_doc["cases"] if case["id"] == "IDS/SEN/HDE/BV-02-C")
    steps = required_ordered_ids(hde)

    # Shared-board hardware_virtual: skipped is valid, passed is rejected
    shared_skip = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        {
            "target": "hardware_virtual",
            "filtered": True,
            "fresh_flash": False,
            "results": [
                {
                    "case": "IDS/SEN/HDE/BV-02-C",
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "requires fresh empty flash store",
                    "steps": [],
                }
            ],
        },
    )
    assert shared_skip["errors"] == []
    assert shared_skip["summary"]["fresh_flash"] is False

    shared_pass = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        {
            "target": "hardware_virtual",
            "filtered": True,
            "fresh_flash": False,
            "results": [
                {
                    "case": "IDS/SEN/HDE/BV-02-C",
                    "variant": "default",
                    "outcome": "passed",
                    "steps": steps,
                }
            ],
        },
    )
    assert any("BLOCKED case expected skipped, got passed" in err for err in shared_pass["errors"])

    # Standalone fresh-flash hardware_virtual: passed is valid, skipped is rejected
    fresh_pass = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        {
            "target": "hardware_virtual",
            "filtered": True,
            "fresh_flash": True,
            "results": [
                {
                    "case": "IDS/SEN/HDE/BV-02-C",
                    "variant": "default",
                    "outcome": "passed",
                    "steps": steps,
                }
            ],
        },
    )
    assert fresh_pass["errors"] == []
    assert fresh_pass["summary"]["fresh_flash"] is True

    fresh_skip = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        {
            "target": "hardware_virtual",
            "filtered": True,
            "fresh_flash": True,
            "results": [
                {
                    "case": "IDS/SEN/HDE/BV-02-C",
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "unexpected skip",
                    "steps": [],
                }
            ],
        },
    )
    assert any("expected passed, got skipped" in err for err in fresh_skip["errors"])


def test_target_transport_rejected_before_collection():
    for extra in (
        ["--target", "hardware_v0_3"],
        ["--target", "native_sim", "--pump-port", "/dev/null", "--phone-hci", "serial:/dev/null"],
        ["--target", "hardware_virtual", "--pump-port", "/dev/null", "--phone-hci", "serial:/dev/null"],
        ["--virtual-pump"],
    ):
        completed = subprocess.run(
            [
                sys.executable,
                "-m",
                "pytest",
                "tests/ble_conformance",
                "--collect-only",
                "-q",
                "-p",
                "no:cacheprovider",
                *extra,
            ],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        output = completed.stdout + completed.stderr
        assert completed.returncode != 0, output
        assert "target" in output or "--virtual-pump" in output


def _line_of(source, needle):
    for number, line in enumerate(source.splitlines(), 1):
        if needle in line:
            return number
    raise AssertionError(needle)


def _run_temp_conformance(tmp_path, cases, deviations, test_source, extra_args=()):
    repo = tmp_path / "repo"
    suite = repo / "tests" / "ble_conformance"
    suite.mkdir(parents=True)
    (repo / "tests" / "ble_common").symlink_to(ROOT.parent / "ble_common", target_is_directory=True)
    for name in ("conftest.py", "mapping.py", "recording.py", "pytest.ini"):
        shutil.copy2(ROOT / name, suite / name)
    (suite / "test_dev.py").write_text(test_source)
    applicability = {
        "schema": 1,
        "revisions": {"IDS": "IDS.TS.p1"},
        "roles": {"IDS": ["SEN"]},
        "targets": {"native_sim": {"transport": "virtual"}},
        "ics": {"IDS": {"IDS 2/1": {"value": True, "sig_reference": "x", "evidence": "x"}}},
    }
    cases_doc = {
        "schema": 1,
        "revisions": {"IDS": "IDS.TS.p1"},
        "expected_counts": {},
        "expected_dispositions": {},
        "exclusions": {},
        "cases": cases,
    }
    deviations_doc = {"schema": 1, "deviations": deviations}
    import yaml

    (suite / "applicability.yaml").write_text(yaml.safe_dump(applicability, sort_keys=False))
    (suite / "cases.yaml").write_text(yaml.safe_dump(cases_doc, sort_keys=False))
    (suite / "deviations.yaml").write_text(yaml.safe_dump(deviations_doc, sort_keys=False))
    report_path = tmp_path / "report.json"
    completed = subprocess.run(
        [
            sys.executable,
            "-m",
            "pytest",
            "tests/ble_conformance",
            "-q",
            "-p",
            "no:cacheprovider",
            "--basetemp",
            str(tmp_path / "pytest-tmp"),
            "--conformance-report",
            str(report_path),
            *extra_args,
        ],
        cwd=repo,
        capture_output=True,
        text=True,
        timeout=60,
    )
    report = json.loads(report_path.read_text())
    return completed, report


def _deviation_for(case_id, match, location, variant="default", **extra):
    deviation = {
        "tc": case_id,
        "variant": variant,
        "target": "native_sim",
        "expected_verdict": "KNOWN_DEVIATION",
        "observed": "mismatch reproduced",
        "issue": "local-test",
        "rationale": "reviewed test deviation",
        "review_status": "reviewed",
        "match": match,
        "location": location,
    }
    deviation.update(extra)
    return deviation


def test_integration_reviewed_deviation_is_xfailed_with_unresolved_json(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_known_deviation():
    assert False, "wrong error code 0xff"
"""
    line = _line_of(source, "assert False")
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(case["id"], "wrong error code 0xff", rf"tests/ble_conformance/test_dev\.py:{line}$")
    completed, report = _run_temp_conformance(
        tmp_path,
        [case],
        [deviation],
        source,
        extra_args=["-n", "2"],
    )
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert "xfailed" in completed.stdout
    assert report["validation_errors"] == []
    assert report["summary"]["known_deviations"] == 1
    assert report["summary"]["full_coverage"] is False
    assert report["results"][0]["outcome"] == "failed"
    assert report["results"][0]["exception_type"] == "AssertionError"


def test_integration_unexpected_pass_of_deviation_fails(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_unexpected_pass():
    assert True
"""
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        r"tests/ble_conformance/test_dev\.py:5$",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [deviation], source)
    assert completed.returncode != 0, completed.stdout + completed.stderr
    assert report["results"][0]["outcome"] == "passed"
    assert any("unexpected pass" in error for error in report["validation_errors"])


def test_integration_unrelated_exception_is_not_masked(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_runtime_error():
    raise RuntimeError("wrong error code 0xff")
"""
    line = _line_of(source, "raise RuntimeError")
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        rf"tests/ble_conformance/test_dev\.py:{line}$",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [deviation], source)
    assert completed.returncode != 0, completed.stdout + completed.stderr
    assert report["results"][0]["outcome"] == "failed"
    assert report["results"][0]["exception_type"] == "RuntimeError"
    assert report["summary"]["known_deviations"] == 0
    assert any("AssertionError" in error for error in report["validation_errors"])


def test_integration_other_variant_is_not_masked(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C", variant="b")
def test_other_variant():
    assert False, "wrong error code 0xff"
"""
    line = _line_of(source, "assert False")
    case = minimal_case(disposition="KNOWN_DEVIATION", variants=["a", "b"])
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        rf"tests/ble_conformance/test_dev\.py:{line}$",
        variant="a",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [deviation], source)
    assert completed.returncode != 0, completed.stdout + completed.stderr
    assert report["results"][0]["variant"] == "b"
    assert report["results"][0]["outcome"] == "failed"
    assert report["summary"]["known_deviations"] == 0
    assert report["validation_errors"]


def test_integration_teardown_failure_is_not_masked(tmp_path):
    source = """import pytest

@pytest.fixture
def bad_teardown():
    yield
    assert False, "wrong error code 0xff"

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_teardown_failure(bad_teardown):
    assert True
"""
    line = _line_of(source, "assert False")
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        rf"tests/ble_conformance/test_dev\.py:{line}$",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [deviation], source)
    assert completed.returncode != 0, completed.stdout + completed.stderr
    assert report["results"][0]["outcome"] == "error"
    assert report["results"][0]["stage"] == "teardown"
    assert report["summary"]["known_deviations"] == 0
    assert report["validation_errors"]


def test_actual_inventory_reflects_feature_and_gap_corrections(inventory):
    applicability, cases_doc, _ = inventory
    for token in ("IDS 3/4", "IDS 3/7", "IDS 3/8"):
        assert applicability["ics"]["IDS"][token]["value"] is False
    assert applicability["ics"]["IDS"]["IDS 3/3"]["value"] is True
    assert applicability["ics"]["IDS"]["IDS 3/6"]["value"] is True
    assert applicability["ics"]["IDS"]["IDS 8/1"]["value"] is True
    assert applicability["ics"]["IDS"]["IDS 8/2"]["value"] is False
    assert "no notification" in applicability["ics"]["CTS"]["CTS 3/11"]["evidence"].lower()
    cases = {case["id"]: case for case in cases_doc["cases"]}
    assert cases["IDS/SEN/CCP/BV-11-C"]["exclusion"] == "ids_isf_template_not_supported"
    hde = cases["IDS/SEN/HDE/BV-02-C"]
    assert applicability["ics"]["IDS"]["IDS 8/10"]["value"] is True
    required = required_ordered_ids(hde)
    assert "pattern_10_profile_template_activated" in required
    assert "pattern_11_basal_rate_profile_time_block_changed" in required
    assert "pending" not in hde["support_note"].lower()
    assert len(required) == 13


def test_blocked_inventory_requires_prerequisite_and_follow_up(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(c for c in cases_doc["cases"] if c["disposition"] == "PASS")
    case["disposition"] = "BLOCKED"
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("BLOCKED needs blocked_prerequisite" in error for error in errors)
    assert any("BLOCKED needs blocked_follow_up" in error for error in errors)

    case["blocked_prerequisite"] = "requires virtual pump battery"
    case["blocked_follow_up"] = "run named bench procedure"
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert not any("BLOCKED needs" in error for error in errors)


def test_target_disposition_validation(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(
        c
        for c in cases_doc["cases"]
        if c["disposition"] == "PASS" and "target_dispositions" not in c
    )
    case["target_dispositions"] = {"hardware_v0_3": "BLOCKED"}
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("BLOCKED needs blocked_prerequisite" in error for error in errors)
    case["blocked_prerequisite"] = "bench battery control"
    case["blocked_follow_up"] = "manual procedure"
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert not any(case["id"] in error and "BLOCKED needs" in error for error in errors)

    case["target_dispositions"] = {"not_a_target": "PASS"}
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("unknown target in target_dispositions" in error for error in errors)

    case["target_dispositions"] = {"hardware_v0_3": "NOT_APPLICABLE"}
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("may not override to NOT_APPLICABLE" in error for error in errors)


def test_blocked_collection_and_results_without_test_are_consistent():
    case = minimal_case(
        disposition="BLOCKED",
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    assert validate_collection({"cases": [case]}, []) == []
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    result = validate_results(applicability, cases_doc, deviations_doc, payload([]))
    assert result["errors"] == []
    assert result["summary"]["blocked"] == 1
    assert result["summary"]["missing_results"] == 0
    assert result["summary"]["full_coverage"] is False


def test_blocked_results_need_skip_reason_and_accept_skip():
    case = minimal_case(
        disposition="BLOCKED",
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    skipped = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": [],
                }
            ]
        ),
    )
    assert skipped["errors"] == []
    assert skipped["summary"]["blocked"] == 1
    assert skipped["summary"]["full_coverage"] is False

    no_reason = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("needs a skip reason" in error for error in no_reason["errors"])

    passed = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("BLOCKED case expected skipped" in error for error in passed["errors"])


def test_target_specific_pass_and_blocked_dispositions():
    case = minimal_case(
        disposition="PASS",
        target_dispositions={"hardware_v0_3": "BLOCKED"},
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    passed = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ]
        ),
    )
    assert passed["errors"] == []
    assert passed["summary"]["full_coverage"] is True

    skipped = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": [],
                }
            ],
            target="hardware_v0_3",
        ),
    )
    assert skipped["errors"] == []
    assert skipped["summary"]["blocked"] == 1
    assert skipped["summary"]["full_coverage"] is False

    unexpected_pass = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ],
            target="hardware_v0_3",
        ),
    )
    assert any("BLOCKED case expected skipped" in error for error in unexpected_pass["errors"])


def test_known_deviation_on_one_target_can_pass_on_another():
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        r"tests/ble_conformance/test_x\.py:12$",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])
    passed_elsewhere = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ],
            target="hardware_v0_3",
        ),
    )
    assert passed_elsewhere["errors"] == []
    assert passed_elsewhere["summary"]["known_deviations"] == 0

    failed_elsewhere = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ],
            target="hardware_v0_3",
        ),
    )
    assert any("has no matching deviation entry" in error for error in failed_elsewhere["errors"])


def test_blocked_target_keeps_skips_without_applying_other_target_deviation():
    case = minimal_case(
        disposition="KNOWN_DEVIATION",
        variants=["all_records__sequence", "greater_or_equal__sequence"],
        target_dispositions={"hardware_v0_3": "BLOCKED"},
        blocked_prerequisite="requires virtual pump history",
        blocked_follow_up="run named bench procedure",
    )
    deviations = [
        _deviation_for(
            case["id"],
            r"Sequence Number \d+ after \d+ does not increment by 1",
            r"tests/ble_conformance/test_x\.py:12$",
            variant=variant,
        )
        for variant in case["variants"]
    ]
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, deviations)
    result = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": variant,
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": [],
                }
                for variant in case["variants"]
            ],
            target="hardware_v0_3",
        ),
    )
    assert result["errors"] == []
    assert result["summary"]["blocked"] == 1
    assert result["summary"]["known_deviations"] == 0
    assert result["summary"]["missing_results"] == 0
    assert result["summary"]["full_coverage"] is False


def test_combined_deviation_requires_exact_mismatch_set():
    case = minimal_case(disposition="KNOWN_DEVIATION")
    deviation = _deviation_for(
        case["id"],
        r"combined mismatches: first; second",
        r"tests/ble_conformance/test_x\.py:12$",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])
    both = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "combined mismatches: first; second",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": [],
                }
            ]
        ),
    )
    assert both["errors"] == []
    assert both["summary"]["known_deviations"] == 1
    for message in ("combined mismatches: first", "combined mismatches: second"):
        partial = validate_results(
            applicability,
            cases_doc,
            deviations_doc,
            payload(
                [
                    {
                        "case": case["id"],
                        "variant": "default",
                        "outcome": "failed",
                        "stage": "call",
                        "exception_type": "AssertionError",
                        "message": message,
                        "location": "tests/ble_conformance/test_x.py:12",
                        "steps": [],
                    }
                ]
            ),
        )
        assert any("does not match declared deviation" in error for error in partial["errors"])
    passed = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("unexpected pass of declared deviation" in error for error in passed["errors"])


def test_reviewed_deviation_accepts_correct_partial_ordered_steps():
    case = minimal_case(
        disposition="PASS",
        ordered=["one", "two", "three"],
    )
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        r"tests/ble_conformance/test_x\.py:12$",
        ordered_step="two",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])
    result = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": ["one", "two"],
                }
            ]
        ),
    )
    assert result["errors"] == []
    assert result["summary"]["known_deviations"] == 1
    assert result["summary"]["unexecuted_steps"] == 1
    assert result["summary"]["full_coverage"] is False

    wrong_prefix = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": ["two", "one"],
                }
            ]
        ),
    )
    assert any("ordered coverage mismatch" in error for error in wrong_prefix["errors"])


def test_filtered_collection_skips_completeness_check():
    case = minimal_case(disposition="PASS")
    cases_doc = {"cases": [case]}
    assert validate_collection(cases_doc, [], check_completeness=True)
    assert validate_collection(cases_doc, [], check_completeness=False) == []


def test_integration_ordered_deviation_accepts_partial_steps(tmp_path):
    source = """import pytest
from recording import record_step

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_ordered_deviation():
    record_step("one")
    record_step("two")
    assert False, "wrong error code 0xff"
"""
    line = _line_of(source, "assert False")
    case = minimal_case(disposition="PASS", ordered=["one", "two", "three"])
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        rf"tests/ble_conformance/test_dev\.py:{line}$",
        ordered_step="two",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [deviation], source)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert report["validation_errors"] == []
    assert report["results"][0]["steps"] == ["one", "two"]
    assert report["summary"]["known_deviations"] == 1
    assert report["summary"]["unexecuted_steps"] == 1


def test_integration_skip_reason_is_recorded_in_json(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_blocked_skip():
    pytest.skip("needs the simulated pump or battery")
"""
    case = minimal_case(
        disposition="BLOCKED",
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [], source)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert report["validation_errors"] == []
    assert report["results"][0]["outcome"] == "skipped"
    assert report["results"][0]["skip_reason"] == "needs the simulated pump or battery"
    assert report["summary"]["blocked"] == 1


def test_required_ordered_steps_honor_support_and_required_flag():
    case = minimal_case(
        disposition="PASS",
        ordered=[
            {"id": "a", "support": "supported"},
            {"id": "b", "support": "not_supported"},
            {"id": "c", "support": "not_supported", "required": True},
        ],
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    good = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": ["a", "c"],
                }
            ]
        ),
    )
    assert good["errors"] == []
    assert good["summary"]["full_coverage"] is True

    extra = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": ["a", "b", "c"],
                }
            ]
        ),
    )
    assert any("ordered coverage mismatch" in error for error in extra["errors"])

    missing = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "passed",
                    "steps": ["a"],
                }
            ]
        ),
    )
    assert any("ordered coverage mismatch" in error for error in missing["errors"])


def test_pending_support_rejected_when_case_not_pending():
    case = minimal_case(
        disposition="PENDING",
        ordered=[{"id": "a", "support": "supported"}, {"id": "b", "support": "pending"}],
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert not any("unresolved support" in error for error in errors)

    case["disposition"] = "PASS"
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("unresolved support: pending entries" in error for error in errors)


def test_ordered_deviation_binds_step_and_reports_partial():
    case = minimal_case(disposition="PASS", ordered=["one", "two", "three"])
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        r"tests/ble_conformance/test_x\.py:12$",
        ordered_step="two",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case, [deviation])
    wrong_step = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "failed",
                    "stage": "call",
                    "exception_type": "AssertionError",
                    "message": "wrong error code 0xff",
                    "location": "tests/ble_conformance/test_x.py:12",
                    "steps": ["one"],
                }
            ]
        ),
    )
    assert any("failure step does not match declared deviation" in error for error in wrong_step["errors"])
    assert wrong_step["summary"]["known_deviations"] == 0


def test_blocked_ordered_skip_counts_unexecuted_steps():
    case = minimal_case(
        disposition="BLOCKED",
        ordered=["one", "two"],
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    applicability, cases_doc, deviations_doc = minimal_results_docs(case)
    skipped = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": [],
                }
            ]
        ),
    )
    assert skipped["errors"] == []
    assert skipped["summary"]["blocked"] == 1
    assert skipped["summary"]["unexecuted_steps"] == 2
    assert skipped["summary"]["full_coverage"] is False

    bad_order = validate_results(
        applicability,
        cases_doc,
        deviations_doc,
        payload(
            [
                {
                    "case": case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": ["two", "one"],
                }
            ]
        ),
    )
    assert any("ordered coverage mismatch" in error for error in bad_order["errors"])

    pass_case = minimal_case(disposition="PASS", ordered=["one", "two"])
    pass_applicability, pass_cases, pass_deviations = minimal_results_docs(pass_case)
    unexpected_skip = validate_results(
        pass_applicability,
        pass_cases,
        pass_deviations,
        payload(
            [
                {
                    "case": pass_case["id"],
                    "variant": "default",
                    "outcome": "skipped",
                    "skip_reason": "needs the simulated pump or battery",
                    "steps": [],
                }
            ]
        ),
    )
    assert any("expected passed, got skipped" in error for error in unexpected_skip["errors"])
    assert any("ordered coverage mismatch" in error for error in unexpected_skip["errors"])


def test_deviation_for_ordered_case_requires_step_binding(inventory):
    applicability, cases_doc, deviations_doc = copy.deepcopy(inventory)
    case = next(c for c in cases_doc["cases"] if c["id"] == "IDS/SEN/HDE/BV-02-C")
    case["disposition"] = "KNOWN_DEVIATION"
    deviation = {
        "tc": case["id"],
        "variant": "default",
        "target": "native_sim",
        "expected_verdict": "KNOWN_DEVIATION",
        "observed": "mismatch",
        "issue": "issue link",
        "rationale": "reviewed",
        "review_status": "reviewed",
        "match": "bad value",
        "location": r"tests/ble_conformance/test_x\.py:12$",
    }
    deviations_doc["deviations"].append(deviation)
    errors = validate_inventory(applicability, cases_doc, deviations_doc)
    assert any("needs ordered_step or ordered_prefix" in error for error in errors)


def test_integration_ordered_deviation_rejects_earlier_iteration(tmp_path):
    def source(fail_step):
        return f"""import pytest
from recording import record_step

STEPS = ["one", "two", "three"]
FAIL_STEP = "{fail_step}"

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_ordered_deviation():
    for step in STEPS:
        record_step(step)
        assert step != FAIL_STEP, "wrong error code 0xff"
"""

    source_expected = source("two")
    line = _line_of(source_expected, "assert step")
    case = minimal_case(disposition="PASS", ordered=["one", "two", "three"])
    deviation = _deviation_for(
        case["id"],
        "wrong error code 0xff",
        rf"tests/ble_conformance/test_dev\.py:{line}$",
        ordered_step="two",
    )
    expected_dir = tmp_path / "expected"
    expected_dir.mkdir()
    completed, report = _run_temp_conformance(expected_dir, [case], [deviation], source_expected)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert report["validation_errors"] == []
    assert report["summary"]["known_deviations"] == 1
    assert report["results"][0]["steps"] == ["one", "two"]

    earlier_dir = tmp_path / "earlier"
    earlier_dir.mkdir()
    completed, report = _run_temp_conformance(earlier_dir, [case], [deviation], source("one"))
    assert completed.returncode != 0, completed.stdout + completed.stderr
    assert report["summary"]["known_deviations"] == 0
    assert report["results"][0]["steps"] == ["one"]
    assert any("failure step does not match declared deviation" in error for error in report["validation_errors"])


def test_integration_blocked_ordered_skip_before_start(tmp_path):
    source = """import pytest

@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
def test_blocked_ordered_skip():
    pytest.skip("needs the simulated pump or battery")
"""
    case = minimal_case(
        disposition="BLOCKED",
        ordered=["one", "two"],
        blocked_prerequisite="requires virtual pump battery",
        blocked_follow_up="run named bench procedure",
    )
    completed, report = _run_temp_conformance(tmp_path, [case], [], source)
    assert completed.returncode == 0, completed.stdout + completed.stderr
    assert report["validation_errors"] == []
    assert report["results"][0]["outcome"] == "skipped"
    assert report["results"][0]["skip_reason"] == "needs the simulated pump or battery"
    assert report["summary"]["unexecuted_steps"] == 2
    assert report["summary"]["blocked"] == 1
