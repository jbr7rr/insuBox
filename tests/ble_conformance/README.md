# BLE Conformance Tests

Engineering pre-compliance tests for the Bluetooth SIG services on the pump. Each SIG test case has one owning pytest function. The tests run on `native_sim` with Bumble in CI and on an isolated bench target. They are not a Bluetooth qualification or clinical verification result.

Private SIG PDFs, extracted text and copied tables stay outside this repository. This directory keeps identifiers, revisions, references, applicability choices and original decisions only.

## Pinned documents

| Suite | Test document | Adopted specification |
|---|---|---|
| IDS | `IDS.TS.p1` | IDS 1.0.1 |
| IDP | `IDP.TS.p2` | IDP 1.0.1 |
| DIS | `DIS.TS.p6` | DIS 1.1 |
| CTS | `CTS.TS.p4` | CTS 1.1 |
| BAS | `BAS.TS.p6` | BAS 1.1 |
| GATT dependencies | `GATT.TS.p26` | Core GATT §6.3 / §6.4 |

Also reviewed: Errata Correction 23224 v1.0 (conformance wording only; no pinned procedure or verdict changes).

## Baseline status

The inventory contains **414** cases from the five service Test Case Mapping Tables.

| Disposition | Count | Meaning |
|---|---:|---|
| `PENDING` | 100 | Applicable work is tracked but not implemented yet. |
| `NOT_APPLICABLE` | 314 | Excluded by an implemented-role or ICS condition, with a recorded reason. |

Three pending applicability choices stay open until the missing ICS/IXIT definitions are reconciled: IDS `4/1..4/4`, IDS `8/1..8/26`, and BAS `4/3`, `4/4`, `2/42`. `applicability.yaml` records the decisions and firmware evidence.

## Files

| File | Purpose |
|---|---|
| `applicability.yaml` | Roles, ICS choices, IXIT values, pending applicability decisions and target capabilities. |
| `cases.yaml` | Full case inventory: ID, revision, reference, condition, disposition, variants, ordered steps, prerequisites and exclusion reason. |
| `deviations.yaml` | Reviewed target-specific mismatches with narrow failure matching. |
| `mapping.py` | Inventory, collection and result validators. |
| `recording.py` | Ordered step collection and JSON report writer. |
| `conftest.py` | Shared BLE fixtures, result capture and session checks. |
| `test_mapping.py` | Real inventory checks and checker self-tests. |

## Run

Virtual CI (same build as the E2E tests):

```bash
west build -d build_ble_e2e -b native_sim/native/64 app -- \
  -DOVERLAY_CONFIG="boards/native_sim.conf;shell.conf;$PWD/tests/ble_test.conf" \
  -DCONFIG_SDL_DISPLAY_USE_HARDWARE_ACCELERATOR=n
.venv-e2e/bin/pytest tests/ble_conformance -n 4 \
  --basetemp=ble-conformance-out \
  --junitxml=ble-conformance.xml \
  --conformance-report=ble-conformance-results.json
```

Hardware bench:

```bash
.venv-e2e/bin/pytest tests/ble_conformance \
  --pump-port /dev/ttyACM2 --phone-hci serial:/dev/ttyACM0,1000000,rtscts \
  --target hardware_v0_3 \
  --basetemp=ble-bench-out --junitxml=ble-bench.xml \
  --conformance-report=ble-bench-results.json
```

Tests can remove bonds, change settings and actuate the pump. Use a dedicated pump disconnected from any person. Never use `tests/ble_test.conf` on a worn pump.

## Adding a test case

1. Change the row in `cases.yaml` from `PENDING` to its expected disposition. Fill `variants` or `ordered` when the procedure has independent variants or an ordered loop.
2. Add one pytest function named from the full TC ID, for example `test_IDS_SEN_RCP_BV_01_C`. Add `@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")`. Put setup, procedure and verdict in the test body in the TS order. Cite the pinned revision, section or table, and one original line for the verdict.
3. For independent variants, use pytest parameters with a marker on each parameter, for example `pytest.param(..., id="v", marks=pytest.mark.tc("TC/ID", variant="v"))`. Variant IDs must match `cases.yaml`.
4. For a prescribed ordered loop, call `record_step("step-id")` from `recording` for each iteration and list the same IDs in `ordered`. A result must cover the full order.
5. For an expected mismatch, add a reviewed entry to `deviations.yaml`. Match only the failing assertion with `match` (regular expression) at the `call` stage. Do not match fixture errors, setup errors or unrelated assertions.
6. Run the suite. The mapping checker rejects unknown IDs, duplicate owners or variants, missing or extra required variants, conflicting dispositions, unexplained exclusions, missing ordered steps and result mismatches.

## Result report

CI writes `ble-conformance-results.json`. The report records the target, whether arguments filtered the run, each executed case with variant/outcome/steps, a summary and any validation errors. A filtered local run sets `filtered: true` and never publishes `full_coverage: true`.
