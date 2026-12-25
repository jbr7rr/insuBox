# Contributing to InsuBox

Thank you for your interest in contributing to InsuBox! Because this firmware controls insulin delivery hardware, we hold all contributions — especially to safety-critical modules — to strict engineering, testing, and review standards.

---

## 1. How to Contribute

1. **Fork and Clone** the repository and set up a Zephyr `v4.5.0` workspace (`west init -l .`, `west update`, `west patch apply`, `west blobs fetch hal_espressif`).
2. **Branch from `dev`** with a focused, single-purpose branch (e.g., `fix/pos-sensor-lut` or `feat/safety-supervisor`).
3. **Run local verification** (`clang-format`, `west twister -T tests --integration`, and target build) before opening a Pull Request.
4. **Open a Pull Request** targeting `dev` with a clear description, test evidence, and any hardware test notes.

> **Issue Policy:** GitHub Issues in this public repository are for **bugs and defects**. Architecture discussions and roadmap proposals belong in PRs or Discussions.

---

## 2. AI-Assisted Contributions Policy

AI coding tools are welcome when used responsibly, under the following mandatory rules:

1. **Mandatory Disclosure:** Every PR that uses AI-assisted code generation must disclose this in the PR description (tool/model and scope of assistance).
2. **Full Human Ownership & Comprehension:** The contributor opening the PR is personally responsible for understanding and defending **every single line** of code submitted. Unverified "drive-by" AI PRs will be closed without review.
3. **Safety-Critical (Class C) Extra Bar:** Any AI-assisted change touching Class C delivery/safety modules (`PumpService`, `InsuBoxDevice`, `Motor`, `Drv8426eDriver`, `PosSensor`, `PosSensorMath`, `EventDispatcher`, `sfloat`, `IStorage`, Watchdog) requires:
   - Explicit human design and line-by-line code review,
   - Unit test coverage meeting the module's target (≥ 90% line & branch; ≥ 95% on `SafetySupervisor` & dosing math), and
   - Bench/hardware verification notes whenever physical actuation, timing, or drivers are affected.

---

## 3. Safety-Critical Coding Standards

All C/C++ code in `insuBox` must follow these rules:

1. **Bounded loops:** Every loop must have a statically provable upper bound.
2. **No dynamic allocation after init:** Do not use `malloc`/`new` after initialization (runtime heap is monitored via `CONFIG_SYS_HEAP_RUNTIME_STATS`).
3. **Function length:** Keep functions to at most **80 lines**.
4. **Runtime checks:** Include explicit `if (...)` precondition/invariant checks (at least 2 per non-trivial function) that log an error and return a safe error/fallback value (`errno`, `false`, `std::nullopt`). Do **not** rely on `__ASSERT` / `assert()` for runtime safety conditions (they can be compiled out); reserve `static_assert` for compile-time invariants.
5. **Scope minimization:** Declare variables at the smallest possible scope.
6. **Checked returns & parameters:** Always check non-void return values and validate inputs.
7. **Preprocessor limits:** Restrict preprocessor use to `#include` and simple macros; avoid token pasting, variadic macros, or recursive macros.
8. **Pointer restrictions:** Maximum one level of pointer dereference; no hidden dereferences in macros or typedefs.
9. **No exceptions or RTTI:** Prefer Zephyr `errno` codes, `std::optional<T>`, and `SFloat` (`include/utils/sfloat.h`).
10. **Service isolation:** Services must communicate exclusively through `EventDispatcher`; direct service-to-service calls are prohibited.

### Code Style & Formatting

- All C/C++ code must be formatted with `clang-format` **23.1.8** (`pip install clang-format==23.1.8`) using the repository `.clang-format` (Allman braces, 4-space indent, 120-column limit).
- CI enforces `clang-format --dry-run --Werror` using `clang-format==23.1.8` on every PR.
- Naming conventions:
  - `lowerCamelCase`: variables and functions
  - `mLowerCamelCase`: class member variables
  - `UpperCamelCase`: structs, classes, and interfaces (`I`-prefixed for abstract interfaces, e.g., `IPumpDevice`)
  - `MACRO_CASE`: macros and constants (`constexpr`)

---

## 4. Pull Request Checklist

Before requesting review, verify:

- [ ] Code passes `clang-format --dry-run --Werror` (with `clang-format==23.1.8`).
- [ ] All unit tests pass (`west twister -T tests --integration --clobber-output`).
- [ ] New/modified logic includes unit tests covering happy paths, boundaries, and fault paths (check coverage with `--coverage --coverage-tool gcovr`).
- [ ] `app/` builds cleanly for `native_sim/native/64` and clinical config keeps `CONFIG_IB_SHELL=n`.
- [ ] AI assistance (if any) is disclosed and every line has been reviewed by a human.
- [ ] Hardware/bench test notes are included if drivers, timing, or hardware behavior changed.

---

## 5. Licensing & Compliance

All contributions are licensed under the **GNU General Public License Version 3 (GPLv3)** (see [LICENSE](LICENSE)).

By submitting a contribution, you confirm that:
- Your contribution is licensed under **GPLv3**.
- You have the right to submit the code, with proper attribution for any third-party GPLv3-compatible code.
- No proprietary or non-GPLv3-compatible code is included.
