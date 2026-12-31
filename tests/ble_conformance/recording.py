"""Trace collection and result recording for conformance tests."""

from __future__ import annotations

import contextvars
import json
from pathlib import Path
from typing import Any

STEPS_KEY = "conformance_steps"


_steps: contextvars.ContextVar[list[str] | None] = contextvars.ContextVar(
    "conformance_steps", default=None
)


def begin_steps(steps: list[str]) -> None:
    _steps.set(steps)


def record_step(step: str) -> None:
    """Record one ordered loop iteration in the active test."""
    if not isinstance(step, str) or not step:
        raise ValueError("step id must be a non-empty string")
    current = _steps.get()
    if current is None:
        raise RuntimeError("record_step() is only valid inside a conformance test")
    current.append(step)


def reset_steps() -> None:
    _steps.set(None)


def mark_item_steps(item: Any) -> None:
    item.stash[STEPS_KEY] = []
    begin_steps(item.stash[STEPS_KEY])


def item_steps(item: Any) -> list[str]:
    return list(item.stash.get(STEPS_KEY, []))


def write_report(path: str | Path, payload: dict[str, Any]) -> None:
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n")


def detect_filtered(args: list[str]) -> bool:
    """Return True when arguments narrow the collected or executed test set."""
    filtering_options = {"-k", "-m", "--lf", "--ff", "--sw", "-x", "--exitfirst", "--maxfail"}
    for arg in args:
        if arg in filtering_options:
            return True
        if any(arg.startswith(opt + "=") for opt in ("-k", "-m", "--maxfail")):
            return True
        if arg.startswith(("-k", "-m")) and len(arg) > 2 and not arg.startswith("--"):
            return True
        if "::" in arg or arg.endswith(".py"):
            return True
    return False
