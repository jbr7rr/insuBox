"""Inventory, collection and result-recording checks."""

from __future__ import annotations

import copy
from pathlib import Path

import pytest

from mapping import (
    CollectedCase,
    collected_from_pytest_items,
    load_inventory,
    validate_collection,
    validate_inventory,
    validate_results,
)
from recording import begin_steps, detect_filtered, record_step, reset_steps

ROOT = Path(__file__).parent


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
        "targets": {"native_sim": {}},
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
    assert cases_doc["expected_dispositions"] == {"NOT_APPLICABLE": 314, "PENDING": 100}


def test_actual_collection_matches_inventory(request, inventory):
    applicability, cases_doc, deviations_doc = inventory
    collected, marker_errors = collected_from_pytest_items(request.session.items)
    assert marker_errors == []
    assert validate_collection(cases_doc, collected) == []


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


def test_baseline_results_are_pending_not_complete(inventory):
    applicability, cases_doc, deviations_doc = inventory
    result = validate_results(applicability, cases_doc, deviations_doc, payload([]))
    assert result["errors"] == []
    assert result["summary"]["pending"] == 100
    assert result["summary"]["not_applicable"] == 314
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
                    "message": "AssertionError: wrong error code 0xff",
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
                    "message": "AssertionError: something else",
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
                    "message": "wrong error code 0xff",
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
