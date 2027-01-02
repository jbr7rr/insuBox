"""Validation and result checking for the BLE conformance inventory.

The functions here are pure enough to test with synthetic inventory and result data.
See README.md for the file schemas.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
from typing import Any, Iterable

import yaml

DISPOSITIONS = {
    "PENDING",
    "NOT_APPLICABLE",
    "BLOCKED",
    "PASS",
    "FAIL",
    "KNOWN_DEVIATION",
}
TEST_REQUIRED_DISPOSITIONS = {"PASS", "FAIL", "KNOWN_DEVIATION"}
RESULT_OUTCOMES = {"passed", "failed", "skipped", "error"}
REVIEW_STATES = {"pending", "reviewed"}
SUPPORT_STATES = {"supported", "not_supported", "pending"}
HARDWARE_TARGETS = {"hardware", "hardware_v0_2", "hardware_v0_3"}
FRESH_FLASH_CASES = {"IDS/SEN/HDE/BV-02-C"}
TOKEN_PATTERN = re.compile(r"\(|\)|AND|OR|NOT|[A-Z]+ \d+[a-z]?/\d+")


@dataclass(frozen=True)
class CollectedCase:
    """One collected pytest item that claims a conformance test case."""

    tc: str
    variant: str = "default"
    owner: str = ""
    nodeid: str = ""


def load_inventory(root: str | Path) -> tuple[dict[str, Any], dict[str, Any], dict[str, Any]]:
    root = Path(root)
    with (root / "applicability.yaml").open() as f:
        applicability = yaml.safe_load(f)
    with (root / "cases.yaml").open() as f:
        cases = yaml.safe_load(f)
    with (root / "deviations.yaml").open() as f:
        deviations = yaml.safe_load(f)
    return applicability, cases, deviations


def collected_from_pytest_items(items: Iterable[Any]) -> tuple[list[CollectedCase], list[str]]:
    collected: list[CollectedCase] = []
    errors: list[str] = []
    for item in items:
        markers = list(item.iter_markers("tc"))
        if not markers:
            continue
        if len(markers) > 1:
            errors.append(f"{item.nodeid}: multiple tc markers")
            continue
        marker = markers[0]
        if len(marker.args) not in (1, 2) or not isinstance(marker.args[0], str) or not marker.args[0]:
            errors.append(f"{item.nodeid}: tc marker needs a test case id")
            continue
        variant = marker.kwargs.get("variant", marker.args[1] if len(marker.args) == 2 else "default")
        if not isinstance(variant, str) or not variant:
            errors.append(f"{item.nodeid}: tc marker variant must be a non-empty string")
            continue
        unknown_kwargs = set(marker.kwargs) - {"variant"}
        if unknown_kwargs:
            errors.append(f"{item.nodeid}: unknown tc marker arguments {sorted(unknown_kwargs)}")
            continue
        function = getattr(item, "function", None)
        module = getattr(item, "module", None)
        owner_name = getattr(function, "__qualname__", getattr(item, "originalname", item.name))
        owner = f"{getattr(module, '__name__', '?')}.{owner_name.split('[')[0]}"
        collected.append(CollectedCase(marker.args[0], variant, owner, item.nodeid))
    return collected, errors


def case_suite(case_id: str) -> str:
    return case_id.split("/", 1)[0]


def case_role(case_id: str) -> str:
    parts = case_id.split("/")
    return parts[1] if len(parts) > 1 else ""


def case_group(case_id: str) -> str:
    return "/".join(case_id.split("/")[:3])


def _entry_id(entry: Any) -> str | None:
    if isinstance(entry, str) and entry:
        return entry
    if isinstance(entry, dict):
        identifier = entry.get("id")
        if isinstance(identifier, str) and identifier:
            return identifier
    return None


def case_variants(case: dict[str, Any]) -> list[str]:
    if "variants" not in case:
        return ["default"]
    variants = case["variants"]
    if not isinstance(variants, list) or not variants:
        return []
    return [identifier for item in variants if (identifier := _entry_id(item)) is not None]


def case_ordered_ids(case: dict[str, Any]) -> list[str]:
    ordered = case.get("ordered", [])
    if not isinstance(ordered, list):
        return []
    return [identifier for item in ordered if (identifier := _entry_id(item)) is not None]


def required_ordered_ids(case: dict[str, Any]) -> list[str]:
    ordered = case.get("ordered", [])
    if not isinstance(ordered, list):
        return []
    required: list[str] = []
    for item in ordered:
        if isinstance(item, str):
            if item:
                required.append(item)
        elif isinstance(item, dict):
            identifier = item.get("id")
            if not isinstance(identifier, str) or not identifier:
                continue
            support = item.get("support")
            is_required = item.get("required", support in (None, "supported"))
            if is_required:
                required.append(identifier)
    return required


def pending_support_ids(case: dict[str, Any]) -> list[str]:
    unresolved: list[str] = []
    for field_name in ("variants", "ordered"):
        entries = case.get(field_name, [])
        if not isinstance(entries, list):
            continue
        for entry in entries:
            if isinstance(entry, dict) and entry.get("support") == "pending":
                identifier = _entry_id(entry)
                if identifier:
                    unresolved.append(identifier)
    return unresolved


def case_disposition(case: dict[str, Any], target: str, fresh_flash: bool = False) -> str | None:
    if fresh_flash and target == "hardware_virtual" and case.get("id") in FRESH_FLASH_CASES:
        return case.get("disposition")
    overrides = case.get("target_dispositions", {})
    if isinstance(overrides, dict):
        if target in overrides:
            return overrides[target]
        if target in HARDWARE_TARGETS and "hardware" in overrides:
            return overrides["hardware"]
    return case.get("disposition")


def resolve_target(
    applicability: dict[str, Any],
    explicit_target: str | None,
    has_pump_port: bool,
    has_phone_hci: bool,
    virtual_pump: bool = False,
) -> tuple[str | None, list[str]]:
    """Select a target and reject target/transport mismatches before execution."""
    errors: list[str] = []
    targets = applicability.get("targets", {})
    if not isinstance(targets, dict):
        return explicit_target, ["applicability.yaml: targets must be a mapping"]
    hardware_transport = bool(has_pump_port or has_phone_hci)
    if explicit_target is None:
        if hardware_transport:
            target = "hardware_virtual" if virtual_pump else "hardware"
        else:
            target = "native_sim"
    else:
        target = explicit_target
    if target not in targets:
        return target, [f"unknown conformance target {target!r}"]
    expected = targets[target].get("transport")
    if expected not in {"virtual", "hardware"}:
        return target, [f"target {target!r} has no valid transport in applicability.yaml"]
    if bool(has_pump_port) != bool(has_phone_hci):
        errors.append("--pump-port and --phone-hci must be used together")
    if virtual_pump and not has_pump_port:
        errors.append("--virtual-pump requires --pump-port")
    if expected == "hardware" and not (has_pump_port and has_phone_hci):
        errors.append(f"target {target!r} needs --pump-port and --phone-hci")
    if expected == "virtual" and hardware_transport:
        errors.append(f"target {target!r} is virtual and cannot use --pump-port or --phone-hci")
    if target == "hardware_virtual" and not virtual_pump:
        errors.append("target 'hardware_virtual' requires --virtual-pump")
    if target in HARDWARE_TARGETS and virtual_pump:
        errors.append(f"target {target!r} cannot use --virtual-pump; use --target hardware_virtual")
    return target, errors


def _tokenize(condition: str) -> list[str]:
    tokens = TOKEN_PATTERN.findall(condition)
    leftover = TOKEN_PATTERN.sub("", condition)
    if leftover.strip():
        raise ValueError(f"invalid applicability expression near {leftover.strip()!r}")
    return tokens


class _ConditionParser:
    def __init__(self, tokens: list[str], values: dict[str, Any]):
        self.tokens = tokens
        self.pos = 0
        self.values = values

    def peek(self) -> str | None:
        return self.tokens[self.pos] if self.pos < len(self.tokens) else None

    def eat(self) -> str:
        if self.pos >= len(self.tokens):
            raise ValueError("unexpected end of applicability expression")
        token = self.tokens[self.pos]
        self.pos += 1
        return token

    def parse(self) -> bool | None:
        value = self.parse_or()
        if self.pos != len(self.tokens):
            raise ValueError(f"unexpected token {self.tokens[self.pos]!r}")
        return value

    def parse_or(self) -> bool | None:
        value = self.parse_and()
        while self.peek() == "OR":
            self.eat()
            right = self.parse_and()
            if value is True or right is True:
                value = True
            elif value is None or right is None:
                value = None
            else:
                value = False
        return value

    def parse_and(self) -> bool | None:
        value = self.parse_not()
        while self.peek() == "AND":
            self.eat()
            right = self.parse_not()
            if value is False or right is False:
                value = False
            elif value is None or right is None:
                value = None
            else:
                value = True
        return value

    def parse_not(self) -> bool | None:
        if self.peek() == "NOT":
            self.eat()
            value = self.parse_not()
            return None if value is None else not value
        if self.peek() == "(":
            self.eat()
            value = self.parse_or()
            if self.eat() != ")":
                raise ValueError("missing closing parenthesis in applicability expression")
            return value
        token = self.eat()
        return self.values.get(token)


def tokenize_condition(condition: str) -> list[str]:
    if not isinstance(condition, str) or not condition.strip():
        raise ValueError("empty applicability expression")
    return _tokenize(condition)


def condition_tokens(condition: str) -> set[str]:
    return {token for token in _tokenize(condition) if token not in {"(", ")", "AND", "OR", "NOT"}}


def evaluate_condition(condition: str, values: dict[str, Any]) -> bool | None:
    return _ConditionParser(_tokenize(condition), values).parse()


def _ics_values(applicability: dict[str, Any], suite: str) -> dict[str, bool | None]:
    values: dict[str, bool | None] = {}
    entries = applicability.get("ics", {}).get(suite, {})
    if not isinstance(entries, dict):
        return values
    for token, entry in entries.items():
        if not isinstance(entry, dict):
            continue
        value = entry.get("value")
        if value == "pending":
            values[token] = True if entry.get("assumed") is True else None
        elif isinstance(value, bool):
            values[token] = value
    return values


def _assumed_ics(applicability: dict[str, Any]) -> list[str]:
    assumed: list[str] = []
    ics = applicability.get("ics", {})
    if not isinstance(ics, dict):
        return assumed
    for entries in ics.values():
        if not isinstance(entries, dict):
            continue
        for token, entry in entries.items():
            if isinstance(entry, dict) and entry.get("assumed") is True:
                assumed.append(token)
    return sorted(assumed)


def validate_inventory(
    applicability: dict[str, Any],
    cases_doc: dict[str, Any],
    deviations_doc: dict[str, Any],
) -> list[str]:
    """Check the reviewed YAML inventories for structure and consistency."""
    errors: list[str] = []
    if applicability.get("schema") != 1:
        errors.append("applicability.yaml: schema must be 1")
    if cases_doc.get("schema") != 1:
        errors.append("cases.yaml: schema must be 1")
    if deviations_doc.get("schema") != 1:
        errors.append("deviations.yaml: schema must be 1")

    revisions = applicability.get("revisions", {})
    if revisions != cases_doc.get("revisions"):
        errors.append("cases.yaml: revisions do not match applicability.yaml")

    assumed_tokens: list[str] = []
    ics = applicability.get("ics", {})
    if not isinstance(ics, dict):
        errors.append("applicability.yaml: ics must be a mapping")
    else:
        for entries in ics.values():
            if not isinstance(entries, dict):
                continue
            for token, entry in entries.items():
                if not isinstance(entry, dict) or "assumed" not in entry:
                    continue
                if entry.get("assumed") is not True or entry.get("value") != "pending":
                    errors.append(
                        f"applicability.yaml: ICS {token} assumed must be true only with value pending"
                    )
                else:
                    assumed_tokens.append(token)
    pending_notes = applicability.get("ixit", {}).get("pending", [])
    if assumed_tokens and not isinstance(pending_notes, list):
        errors.append("applicability.yaml: ixit.pending must be a list")
        pending_notes = []
    for token in assumed_tokens:
        if not any(isinstance(note, str) and token in note for note in pending_notes):
            errors.append(f"applicability.yaml: assumed ICS choice {token} must be listed in ixit.pending")

    cases = cases_doc.get("cases", [])
    if not isinstance(cases, list):
        errors.append("cases.yaml: cases must be a list")
        return errors

    exclusions = cases_doc.get("exclusions", {})
    if not isinstance(exclusions, dict):
        errors.append("cases.yaml: exclusions must be a mapping")
        exclusions = {}
    for key, reason in exclusions.items():
        if not isinstance(key, str) or not key or not isinstance(reason, str) or not reason.strip():
            errors.append(f"cases.yaml: exclusion {key!r} has no reason")

    roles = applicability.get("roles", {})
    targets = applicability.get("targets", {})
    if not isinstance(targets, dict) or not targets:
        errors.append("applicability.yaml: targets must be a non-empty mapping")

    seen: dict[str, dict[str, Any]] = {}
    for index, case in enumerate(cases):
        if not isinstance(case, dict):
            errors.append(f"cases.yaml: case #{index + 1} is not a mapping")
            continue
        case_id = case.get("id")
        if not isinstance(case_id, str) or not case_id:
            errors.append(f"cases.yaml: case #{index + 1} has no id")
            continue
        if case_id in seen:
            errors.append(f"cases.yaml: duplicate case id {case_id}")
            continue
        seen[case_id] = case
        suite = case_suite(case_id)
        if suite not in revisions:
            errors.append(f"{case_id}: unknown suite {suite!r}")
            continue
        if case.get("revision") != revisions[suite]:
            errors.append(f"{case_id}: revision must be {revisions[suite]}")
        reference = case.get("reference")
        if not isinstance(reference, str) or not reference.strip():
            errors.append(f"{case_id}: reference is required")
        condition = case.get("applicability")
        if not isinstance(condition, str) or not condition.strip():
            errors.append(f"{case_id}: applicability condition is required")
            continue
        try:
            tokens = condition_tokens(condition)
        except ValueError as exc:
            errors.append(f"{case_id}: {exc}")
            continue

        disposition = case.get("disposition")
        if disposition not in DISPOSITIONS:
            errors.append(f"{case_id}: unknown disposition {disposition!r}")
            continue

        for field_name, value_label in (("variants", "variant ids"), ("ordered", "ordered steps")):
            if field_name not in case:
                continue
            entries = case[field_name]
            if not isinstance(entries, list) or not entries:
                errors.append(f"{case_id}: {field_name} must be a non-empty list")
                continue
            identifiers: list[str] = []
            for entry in entries:
                if isinstance(entry, str):
                    identifier = entry
                    support = None
                elif isinstance(entry, dict):
                    identifier = entry.get("id")
                    support = entry.get("support")
                    extra = set(entry) - {"id", "support", "note", "required"}
                    if extra:
                        errors.append(f"{case_id}: {field_name} entry has unknown fields {sorted(extra)}")
                    if support is not None and support not in SUPPORT_STATES:
                        errors.append(f"{case_id}: {field_name} entry {identifier!r} has invalid support {support!r}")
                    if "required" in entry and not isinstance(entry["required"], bool):
                        errors.append(f"{case_id}: {field_name} entry {identifier!r} required must be boolean")
                    note = entry.get("note")
                    if note is not None and (not isinstance(note, str) or not note.strip()):
                        errors.append(f"{case_id}: {field_name} entry {identifier!r} has an empty note")
                else:
                    identifier = None
                if not isinstance(identifier, str) or not identifier:
                    errors.append(f"{case_id}: {field_name} entries need non-empty ids")
                    continue
                identifiers.append(identifier)
            if len(identifiers) != len(set(identifiers)):
                errors.append(f"{case_id}: duplicate {value_label}")
        if "prerequisites" in case:
            prereqs = case["prerequisites"]
            if not isinstance(prereqs, list) or any(not isinstance(v, str) or not v for v in prereqs):
                errors.append(f"{case_id}: prerequisites must be a list of non-empty strings")

        target_overrides = case.get("target_dispositions")
        blocked_required = disposition == "BLOCKED"
        if target_overrides is not None:
            if not isinstance(target_overrides, dict) or not target_overrides:
                errors.append(f"{case_id}: target_dispositions must be a non-empty mapping")
            else:
                for target_name, override in target_overrides.items():
                    if not isinstance(target_name, str) or target_name not in targets:
                        errors.append(f"{case_id}: unknown target in target_dispositions: {target_name!r}")
                    if override not in DISPOSITIONS:
                        errors.append(f"{case_id}: unknown target disposition {override!r}")
                    elif override == "NOT_APPLICABLE":
                        errors.append(f"{case_id}: target_dispositions may not override to NOT_APPLICABLE")
                    elif override == "BLOCKED":
                        blocked_required = True
        if blocked_required:
            prerequisite = case.get("blocked_prerequisite")
            follow_up = case.get("blocked_follow_up")
            if not isinstance(prerequisite, str) or not prerequisite.strip():
                errors.append(f"{case_id}: BLOCKED needs blocked_prerequisite")
            if not isinstance(follow_up, str) or not follow_up.strip():
                errors.append(f"{case_id}: BLOCKED needs blocked_follow_up")
        dispositions = {disposition}
        if isinstance(target_overrides, dict):
            dispositions.update(target_overrides.values())
        if any(disp != "PENDING" for disp in dispositions) and pending_support_ids(case):
            errors.append(
                f"{case_id}: unresolved support: pending entries {pending_support_ids(case)} are only allowed while disposition is PENDING"
            )

        exclusion = case.get("exclusion")
        if disposition == "NOT_APPLICABLE":
            if not isinstance(exclusion, str) or not exclusion or exclusion not in exclusions:
                errors.append(f"{case_id}: NOT_APPLICABLE needs a defined exclusion reason")
        elif exclusion is not None:
            errors.append(f"{case_id}: only NOT_APPLICABLE cases may set an exclusion")

        allowed_roles = roles.get(suite, [])
        role = case_role(case_id)
        if role not in allowed_roles:
            if disposition != "NOT_APPLICABLE":
                errors.append(f"{case_id}: role {role} is not implemented but disposition is {disposition}")
            continue

        available = _ics_values(applicability, suite)
        missing_tokens = sorted(tokens - set(available))
        if missing_tokens:
            errors.append(f"{case_id}: missing ICS choices for {', '.join(missing_tokens)}")
            continue
        try:
            value = evaluate_condition(condition, available)
        except ValueError as exc:
            errors.append(f"{case_id}: {exc}")
            continue
        if value is False:
            if disposition != "NOT_APPLICABLE":
                errors.append(f"{case_id}: applicability is false but disposition is {disposition}")
            elif not isinstance(exclusion, str) or not exclusion:
                errors.append(f"{case_id}: unexplained exclusion")
            if target_overrides:
                errors.append(f"{case_id}: excluded case cannot set target_dispositions")
        elif value is True:
            if disposition == "NOT_APPLICABLE":
                errors.append(f"{case_id}: applicability is true but disposition is NOT_APPLICABLE")
        else:
            if disposition not in {"PENDING", "BLOCKED"}:
                errors.append(f"{case_id}: applicability is pending but disposition is {disposition}")

    expected_counts = cases_doc.get("expected_counts", {})
    if not isinstance(expected_counts, dict):
        errors.append("cases.yaml: expected_counts must be a mapping")
    else:
        actual_total = len(seen)
        if expected_counts.get("total") != actual_total:
            errors.append(
                f"cases.yaml: expected {expected_counts.get('total')} cases, found {actual_total}"
            )
        actual_suites: dict[str, int] = {}
        actual_groups: dict[str, int] = {}
        for case_id in seen:
            actual_suites[case_suite(case_id)] = actual_suites.get(case_suite(case_id), 0) + 1
            actual_groups[case_group(case_id)] = actual_groups.get(case_group(case_id), 0) + 1
        if expected_counts.get("suites") != actual_suites:
            errors.append("cases.yaml: suite counts do not match expected_counts.suites")
        if expected_counts.get("groups") != actual_groups:
            errors.append("cases.yaml: group counts do not match expected_counts.groups")

    actual_dispositions: dict[str, int] = {}
    for case in seen.values():
        disp = case.get("disposition")
        if disp in DISPOSITIONS:
            actual_dispositions[disp] = actual_dispositions.get(disp, 0) + 1
    if cases_doc.get("expected_dispositions") != actual_dispositions:
        errors.append("cases.yaml: dispositions do not match expected_dispositions")

    deviations = deviations_doc.get("deviations", [])
    if not isinstance(deviations, list):
        errors.append("deviations.yaml: deviations must be a list")
        deviations = []
    deviation_keys: set[tuple[str, str, str]] = set()
    required_dev_fields = (
        "tc",
        "target",
        "expected_verdict",
        "observed",
        "issue",
        "rationale",
        "review_status",
        "match",
        "location",
    )
    for index, deviation in enumerate(deviations):
        if not isinstance(deviation, dict):
            errors.append(f"deviations.yaml: deviation #{index + 1} is not a mapping")
            continue
        missing = [field for field in required_dev_fields if not deviation.get(field)]
        if missing:
            errors.append(f"deviations.yaml: deviation #{index + 1} missing {', '.join(missing)}")
            continue
        tc = deviation["tc"]
        variant = deviation.get("variant", "default")
        target = deviation["target"]
        if tc not in seen:
            errors.append(f"deviations.yaml: unknown test case {tc}")
        elif variant not in case_variants(seen[tc]):
            errors.append(f"deviations.yaml: unknown variant {variant} for {tc}")
        if target != "any" and target not in targets:
            errors.append(f"deviations.yaml: unknown target {target}")
        case = seen.get(tc)
        if case is not None:
            ordered_ids = required_ordered_ids(case)
            has_step = "ordered_step" in deviation
            has_prefix = "ordered_prefix" in deviation
            if ordered_ids:
                if not (has_step or has_prefix):
                    errors.append(f"deviations.yaml: ordered case {tc} needs ordered_step or ordered_prefix")
                if has_step:
                    step = deviation["ordered_step"]
                    if not isinstance(step, str) or step not in ordered_ids:
                        errors.append(f"deviations.yaml: {tc} ordered_step must be one of its ordered steps")
                if has_prefix:
                    prefix = deviation["ordered_prefix"]
                    if (
                        not isinstance(prefix, list)
                        or not prefix
                        or any(not isinstance(item, str) for item in prefix)
                        or ordered_ids[: len(prefix)] != prefix
                    ):
                        errors.append(f"deviations.yaml: {tc} ordered_prefix must match an ordered prefix")
            elif has_step or has_prefix:
                errors.append(f"deviations.yaml: {tc} is not an ordered case")
        if deviation["review_status"] not in REVIEW_STATES:
            errors.append(f"deviations.yaml: invalid review_status for {tc}")
        if deviation.get("expected_verdict") not in {"KNOWN_DEVIATION", "FAIL"}:
            errors.append(f"deviations.yaml: invalid expected_verdict for {tc}")
        for regex_field in ("match", "location"):
            try:
                re.compile(deviation[regex_field])
            except re.error as exc:
                errors.append(f"deviations.yaml: invalid {regex_field} regex for {tc}: {exc}")
        key = (tc, variant, target)
        if key in deviation_keys:
            errors.append(f"deviations.yaml: duplicate deviation for {tc} {variant} on {target}")
        deviation_keys.add(key)

    return errors


def validate_collection(
    cases_doc: dict[str, Any],
    collected: Iterable[CollectedCase],
    check_completeness: bool = True,
) -> list[str]:
    """Check collected pytest owners against the case inventory and required variants."""
    errors: list[str] = []
    cases = {case["id"]: case for case in cases_doc.get("cases", []) if "id" in case}
    by_tc: dict[str, list[CollectedCase]] = {}
    seen_items: set[tuple[str, str]] = set()
    for item in collected:
        if item.tc not in cases:
            errors.append(f"unknown test case id in collection: {item.tc} ({item.nodeid or item.owner})")
            continue
        if not isinstance(item.variant, str) or not item.variant:
            errors.append(f"{item.tc}: collected item has no variant id ({item.nodeid or item.owner})")
            continue
        if not item.owner:
            errors.append(f"{item.tc} {item.variant}: collected item has no owner")
        key = (item.tc, item.variant)
        if key in seen_items:
            errors.append(f"{item.tc} {item.variant}: duplicate owner/variant")
        seen_items.add(key)
        by_tc.setdefault(item.tc, []).append(item)

    for case_id, items in by_tc.items():
        owners = {item.owner for item in items if item.owner}
        if len(owners) > 1:
            errors.append(f"{case_id}: multiple owning functions: {', '.join(sorted(owners))}")

    for case_id, case in cases.items():
        items = by_tc.get(case_id, [])
        disposition = case.get("disposition")
        required = set(case_variants(case))
        collected_variants = {item.variant for item in items}
        if disposition == "NOT_APPLICABLE" and items:
            errors.append(f"{case_id}: collected test conflicts with NOT_APPLICABLE disposition")
            continue
        if disposition == "PENDING" and items:
            errors.append(f"{case_id}: collected test conflicts with PENDING disposition")
            continue
        if disposition in TEST_REQUIRED_DISPOSITIONS:
            if not items:
                if check_completeness:
                    errors.append(f"{case_id}: missing required test variants {sorted(required)}")
            else:
                missing = sorted(required - collected_variants)
                extra = sorted(collected_variants - required)
                if missing and check_completeness:
                    errors.append(f"{case_id}: missing required variants {missing}")
                if extra:
                    errors.append(f"{case_id}: extra variants {extra}")
        elif disposition == "BLOCKED" and items:
            missing = sorted(required - collected_variants)
            extra = sorted(collected_variants - required)
            if missing:
                errors.append(f"{case_id}: missing required variants {missing}")
            if extra:
                errors.append(f"{case_id}: extra variants {extra}")
    return errors


def _result_deviation(
    deviations: list[dict[str, Any]],
    tc: str,
    variant: str,
    target: str,
) -> dict[str, Any] | None:
    for deviation in deviations:
        if deviation.get("tc") != tc:
            continue
        if deviation.get("variant", "default") != variant:
            continue
        if deviation.get("target") not in (target, "any"):
            continue
        return deviation
    return None


def _ordered_failure_matches(deviation: dict[str, Any], steps: Any) -> bool:
    if "ordered_step" in deviation:
        if not isinstance(steps, list) or not steps or steps[-1] != deviation["ordered_step"]:
            return False
    if "ordered_prefix" in deviation:
        if not isinstance(steps, list) or steps != deviation["ordered_prefix"]:
            return False
    return True


def _failure_matches(deviation: dict[str, Any], result: dict[str, Any]) -> bool:
    if result.get("outcome") != "failed":
        return False
    if result.get("stage", "call") != "call":
        return False
    if result.get("exception_type") != "AssertionError":
        return False
    message = result.get("message", "")
    location = result.get("location", "")
    if not isinstance(message, str) or not isinstance(location, str):
        return False
    if not (re.search(deviation["match"], message) and re.search(deviation["location"], location)):
        return False
    return _ordered_failure_matches(deviation, result.get("steps"))


def matching_reviewed_deviation(
    deviations: list[dict[str, Any]],
    tc: str,
    variant: str,
    target: str,
    outcome: str,
    stage: str,
    exception_type: str | None,
    message: str | None,
    location: str | None,
    steps: list[str] | None = None,
) -> dict[str, Any] | None:
    deviation = _result_deviation(deviations, tc, variant, target)
    if deviation is None or deviation.get("review_status") != "reviewed":
        return None
    candidate = {
        "outcome": outcome,
        "stage": stage,
        "exception_type": exception_type,
        "message": message,
        "location": location,
        "steps": steps if steps is not None else [],
    }
    return deviation if _failure_matches(deviation, candidate) else None


def validate_results(
    applicability: dict[str, Any],
    cases_doc: dict[str, Any],
    deviations_doc: dict[str, Any],
    payload: dict[str, Any],
) -> dict[str, Any]:
    """Validate recorded test results and return errors plus a summary."""
    errors: list[str] = []
    cases = {case["id"]: case for case in cases_doc.get("cases", []) if "id" in case}
    deviations = deviations_doc.get("deviations", [])
    targets = applicability.get("targets", {})
    target = payload.get("target")
    filtered = bool(payload.get("filtered", False))
    fresh_flash = bool(payload.get("fresh_flash", False))
    if not isinstance(target, str) or not target:
        errors.append("report: target is required")
        target = ""
    elif target not in targets:
        errors.append(f"report: unknown target {target!r}")
    if not isinstance(payload.get("filtered", False), bool):
        errors.append("report: filtered must be a boolean")
    if not isinstance(payload.get("fresh_flash", False), bool):
        errors.append("report: fresh_flash must be a boolean")
    elif fresh_flash and target != "hardware_virtual":
        errors.append("report: fresh_flash is only valid for target 'hardware_virtual'")
    results = payload.get("results", [])
    if not isinstance(results, list):
        errors.append("report: results must be a list")
        results = []

    for case_id, case in cases.items():
        if case_disposition(case, target, fresh_flash=fresh_flash) != "PENDING" and pending_support_ids(case):
            errors.append(
                f"{case_id}: unresolved support: pending entries {pending_support_ids(case)} are only allowed while disposition is PENDING"
            )
    seen: set[tuple[str, str]] = set()
    result_counts = {outcome: 0 for outcome in RESULT_OUTCOMES}
    known_deviations = 0
    unexecuted_steps = 0
    for index, result in enumerate(results):
        if not isinstance(result, dict):
            errors.append(f"report: result #{index + 1} is not a mapping")
            continue
        tc = result.get("case")
        variant = result.get("variant", "default")
        outcome = result.get("outcome")
        if tc not in cases:
            errors.append(f"report: unknown test case {tc!r}")
            continue
        if variant not in case_variants(cases[tc]):
            errors.append(f"report: unknown variant {variant!r} for {tc}")
            continue
        if outcome not in RESULT_OUTCOMES:
            errors.append(f"{tc} {variant}: unknown result outcome {outcome!r}")
            continue
        result_counts[outcome] += 1
        key = (tc, variant)
        if key in seen:
            errors.append(f"{tc} {variant}: duplicate result")
            continue
        seen.add(key)
        case = cases[tc]
        disposition = case_disposition(case, target, fresh_flash=fresh_flash)
        if disposition in {"NOT_APPLICABLE", "PENDING"}:
            errors.append(f"{tc} {variant}: result conflicts with {disposition} disposition")
            continue

        steps = result.get("steps", [])
        ordered = required_ordered_ids(case)
        if not isinstance(steps, list):
            errors.append(f"{tc} {variant}: steps must be a list")
            steps = []

        deviation = _result_deviation(deviations, tc, variant, target)
        stage = result.get("stage", "call")
        message = result.get("message", "")
        skip_reason = result.get("skip_reason")
        known_deviation = False
        valid_blocked_skip = False
        if deviation is not None:
            if deviation.get("review_status") != "reviewed":
                errors.append(f"{tc} {variant}: declared deviation is not reviewed")
            elif outcome == "passed":
                errors.append(f"{tc} {variant}: unexpected pass of declared deviation")
            elif outcome != "failed" or stage != "call":
                errors.append(
                    f"{tc} {variant}: deviation does not mask {outcome} at {stage} stage"
                )
            elif result.get("exception_type") != "AssertionError":
                errors.append(
                    f"{tc} {variant}: deviation does not match AssertionError failure type"
                )
            elif not isinstance(message, str) or not re.search(deviation["match"], message):
                errors.append(f"{tc} {variant}: failure does not match declared deviation")
            elif not isinstance(result.get("location"), str) or not re.search(
                deviation["location"], result["location"]
            ):
                errors.append(f"{tc} {variant}: failure location does not match declared deviation")
            elif not _ordered_failure_matches(deviation, steps):
                errors.append(f"{tc} {variant}: failure step does not match declared deviation")
            else:
                known_deviation = True
                known_deviations += 1
        else:
            if disposition == "PASS":
                if outcome != "passed":
                    reason = f" (reason: {skip_reason})" if outcome == "skipped" and skip_reason else ""
                    errors.append(f"{tc} {variant}: expected passed, got {outcome}{reason}")
            elif disposition == "FAIL":
                errors.append(f"{tc} {variant}: recorded FAIL result")
            elif disposition == "BLOCKED":
                if outcome != "skipped":
                    errors.append(f"{tc} {variant}: BLOCKED case expected skipped, got {outcome}")
                elif not isinstance(skip_reason, str) or not skip_reason.strip():
                    errors.append(f"{tc} {variant}: skipped BLOCKED case needs a skip reason")
                else:
                    valid_blocked_skip = True
            elif disposition == "KNOWN_DEVIATION":
                if outcome != "passed":
                    errors.append(f"{tc} {variant}: KNOWN_DEVIATION case has no matching deviation entry")

        if ordered and steps != ordered:
            if (known_deviation or valid_blocked_skip) and steps == ordered[: len(steps)]:
                unexecuted_steps += len(ordered) - len(steps)
            else:
                unexecuted_steps += sum(
                    1
                    for index, step in enumerate(ordered)
                    if index >= len(steps) or steps[index] != step
                )
                errors.append(
                    f"{tc} {variant}: ordered coverage mismatch, expected {ordered!r}, got {steps!r}"
                )

    missing_results = 0
    for case_id, case in cases.items():
        disposition = case_disposition(case, target, fresh_flash=fresh_flash)
        if disposition not in TEST_REQUIRED_DISPOSITIONS:
            continue
        for variant in case_variants(case):
            if (case_id, variant) not in seen:
                missing_results += 1
                if not filtered:
                    errors.append(f"{case_id} {variant}: missing test result")

    expected_counts = {disposition: 0 for disposition in DISPOSITIONS}
    for case in cases.values():
        disposition = case_disposition(case, target, fresh_flash=fresh_flash)
        if disposition in expected_counts:
            expected_counts[disposition] += 1
    pending = expected_counts["PENDING"]
    not_applicable = expected_counts["NOT_APPLICABLE"]
    blocked = expected_counts["BLOCKED"]
    assumed_ics = _assumed_ics(applicability)
    full_coverage = (
        not filtered
        and pending == 0
        and blocked == 0
        and missing_results == 0
        and unexecuted_steps == 0
        and known_deviations == 0
        and not assumed_ics
        and not errors
    )
    summary = {
        "target": target,
        "filtered": filtered,
        "fresh_flash": fresh_flash,
        "full_coverage": full_coverage,
        "cases_total": len(cases),
        "pending": pending,
        "not_applicable": not_applicable,
        "blocked": blocked,
        "known_deviations": known_deviations,
        "missing_results": missing_results,
        "unexecuted_steps": unexecuted_steps,
        "assumed_ics": assumed_ics,
        "results": result_counts,
    }
    return {"errors": errors, "summary": summary, "full_coverage": full_coverage}
