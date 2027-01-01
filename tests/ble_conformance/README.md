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

Selected IXIT inputs: `IDS_IXIT_p3` (IDS sheet), `IDP_IDS_IXIT_p1` (IDP sheet) and `BAS_IXIT_p0` (BAS sheet). The older IDS sheet in `IDP_IDS_IXIT_p1` is superseded by `IDS_IXIT_p3`. IXIT sheets supply test parameter values only; they do not resolve missing ICS definitions.

## Baseline status

The inventory contains **414** cases from the five service Test Case Mapping Tables.

| Disposition | Count | Meaning |
|---|---:|---|
| `PASS` | 81 | Executable conformance test implemented for the listed variants. |
| `KNOWN_DEVIATION` | 14 | Reviewed mismatch; reported as unresolved conformance. |
| `PENDING` | 0 | Applicable work is tracked but not implemented yet. |
| `NOT_APPLICABLE` | 313 | Excluded by an implemented-role or ICS condition, with a recorded reason. |
| `BLOCKED` | 6 | Applicable case whose required prerequisite or instrumentation is unavailable. |

### Cases by service

| Service | Total | PASS | KNOWN_DEVIATION | BLOCKED | NOT_APPLICABLE | PENDING |
|---|---:|---:|---:|---:|---:|---:|
| DIS | 13 | 6 | 0 | 0 | 7 | 0 |
| BAS | 138 | 5 | 0 | 0 | 133 | 0 |
| IDP | 141 | 3 | 0 | 0 | 138 | 0 |
| CTS | 21 | 8 | 6 | 0 | 7 | 0 |
| IDS | 101 | 59 | 8 | 6 | 28 | 0 |
| **Total** | **414** | **81** | **14** | **6** | **313** | **0** |

### Cases by target

Target counts apply the overrides in `applicability.yaml` and `cases.yaml`.

| Target | Recorded run | Total | PASS | KNOWN_DEVIATION | BLOCKED | NOT_APPLICABLE | PENDING |
|---|---|---:|---:|---:|---:|---:|---:|
| `native_sim` | CI and local | 414 | 79 | 14 | 8 | 313 | 0 |
| `hardware` | Bench pending | 414 | 61 | 10 | 30 | 313 | 0 |
| `hardware_v0_2` | Bench pending | 414 | 61 | 10 | 30 | 313 | 0 |
| `hardware_v0_3` | Bench pending | 414 | 61 | 10 | 30 | 313 | 0 |

`native_sim` adds two blocked IDP scan-response cases to the six global blocks. Hardware targets add 24 `virtual_only` blocked cases; four of those are `KNOWN_DEVIATION` on `native_sim` (`IDS/SEN/CCP/BV-01-C`, `IDS/SEN/RAR/BV-01-C`, `IDS/SEN/HDE/BV-01-C`, `IDS/SEN/HDE/BV-02-C`) and are blocked on hardware before deviation verification. Only `native_sim` has recorded results in this repository; the hardware rows are expected target dispositions, not executed bench results.

A full `native_sim` run with `--conformance-report` records 118 passed variant rows, 15 failed variant rows classified as reviewed deviations (reported as xfailed in pytest), 8 skipped rows (six global blocks plus the two `native_sim` IDP blocks), 313 not-applicable cases, 0 pending, 0 missing results and 0 unexecuted steps, with no validation errors. `full_coverage` remains `false` because deviations, blocked cases and four assumed IDS ICS choices remain.

Implemented cases: `DIS/SR/SGGIT/SER/BV-01-C` and `DIS/SR/SGGIT/CHA/BV-01-C`, `BV-02-C`, `BV-03-C`, `BV-05-C`, `BV-07-C` in `test_dis.py`; `BAS/SR/SGGIT/SER/BV-01-C`, `BAS/SR/SGGIT/CHA/BV-13-C`, `BAS/SR/CON/BV-01-C`, `BAS/SR/CN/BV-01-C` and `BAS/SR/CN/BV-21-C` in `test_bas.py`; `IDP/SEN/IDSA/BV-01-C`, `BV-02-C` and `BV-03-C` in `test_idp.py`; `CTS/SR/SGGIT/SER/BV-01-C`, `CTS/SR/SGGIT/CHA/BV-02-C`, `CTS/SR/SGGIT/CHA/BV-04-C`, `CTS/SR/CCR/BV-01-C`, `CTS/SR/CCR/BV-02-C`, `CTS/SR/CCC/BV-01-C`, `CTS/SR/CSP/BV-01-C` to `BV-04-C`, `CTS/SR/CCW/BV-01-C`, `CTS/SR/CCW/BI-01-C`, `CTS/SR/CCW/BV-02-C` and `CTS/SR/CCW/BI-02-C` in `test_cts.py`; and IDS discovery, configuration and reads in `test_ids_gatt.py` and Status Reader procedures in `test_ids_status_reader.py`: `IDS/SEN/SGGIT/SER/BV-01-C`, `IDS/SEN/SGGIT/CHA/BV-02-C` to `BV-11-C` (including `BV-11-C` as a known deviation), `IDS/SEN/CON/BV-01-C` to `BV-08-C`, `IDS/SEN/CR/BV-01-C` to `BV-04-C`, `IDS/SEN/RCP/BV-01-C` (known deviation), `BV-02-C`, `BV-04-C` to `BV-07-C`, `BV-09-C`, and `IDS/SEN/RCPE/BI-01-C`, `BI-02-C`, `BI-05-C`; and the IDS Command Control Point cases in `test_ids_command.py`: `IDS/SEN/CCP/BV-01-C` (known deviation), `BV-02-C` (known deviation), `BV-03-C` to `BV-06-C`, `BV-10-C`, `BV-14-C`, `BV-16-C`, `BV-19-C`, `BV-21-C`, `BV-22-C`, `BV-25-C`, `BV-26-C` (known deviation), `BV-27-C`, and `IDS/SEN/CCPE/BI-02-C`, `BI-03-C`, `BI-06-C`, `BI-07-C`; and the IDS Record Access Control Point cases in `test_ids_history.py`: `IDS/SEN/RAN/BV-01-C`, `BV-02-C`, `IDS/SEN/RAR/BV-01-C` (known deviation on sequence gaps), `IDS/SEN/RAA/BV-01-C`, and `IDS/SEN/RAE/BI-01-C` to `BI-06-C`; plus the IDS History Data cases in `test_ids_history.py`: `IDS/SEN/HDE/BV-01-C` (known deviation on sequence gaps) and `IDS/SEN/HDE/BV-02-C` (combined known deviation for missing pattern 11 event and pattern 12 warning flag); and the general error handling cases in `test_ids_common_errors.py`: `IDS/SEN/CBE/BI-01-C`, `BI-02-C`, `BI-03-C`; `IDS/SEN/CBE/BI-04-C` is `BLOCKED` because its initial condition requires a configurable, unconfigured basal profile template and the pump has one configured active template with no Upper Tester or command path to leave it unconfigured (issue #83). `IDS/SEN/RAD/BV-01-C` is not applicable because Delete Stored Records is optional and the product refuses deletion; the existing E2E history test also checks that the refusal leaves the stored record count unchanged. `IDS/SEN/SGGIT/ISFC/BV-12-C` is `BLOCKED` because no Upper Tester capability exists to change IDD Features; `IDS/SEN/RCPE/BI-03-C` and `IDS/SEN/CCP/BV-28-C` are `BLOCKED` because the pump always has one configured active profile template and no Upper Tester control can establish the required zero/inactive template states; `IDS/SEN/CCPE/BI-05-C` and `BI-08-C` are `BLOCKED` because their initial conditions require more than one basal rate profile template; `IDS/SEN/RCP/BV-03-C` is not applicable because the product supports one active bolus (IDS.TS.p1 §4.6.1 Table 4.7 selects `BV-02-C`). The DIS, BAS, CTS and IDS GGIT cases use the shared GATT.TS.p26 §6.3 procedures in `../ble_common/ggit.py`.

Applicability and IXIT choices still open: IDS `4/1..4/4` labels are missing from the local IDS.ICS.p5 set. They are recorded as pending with an explicit `assumed: true` flag and listed in `ixit.pending` so `IDS/SEN/CCP/BV-03-C` to `BV-05-C` can execute; this is an open assumption, not reconciled applicability. The IXIT not-configured profile template number is not applicable because the single basal template is configured and active from boot. `applicability.yaml` records the choices and firmware evidence. IDS `3a/2` is true because the IDD Features value can change across USB-C firmware updates over the device lifetime. IDS `3/1..3/16` follow the IDD Features flag order (inferred; ICS document absent); IDS `8/1..8/26` follow the Table 4.22 pattern order (inferred; ICS document absent); `BOLUS 1/1` records the Table 4.7 single/multiple active-bolus selection.

Recorded expected gaps: `IDS/SEN/CCP/BV-01-C` (IDD Status indication follows the Command CP response, issue #81), `IDS/SEN/CCP/BV-02-C` (Flight Mode refused, `insubox-dhf#23`), `IDS/SEN/CCP/BV-26-C` (Reset Template Status refused for the always-active template, issue #83), `IDS/SEN/RAR/BV-01-C` and `IDS/SEN/HDE/BV-01-C` (sequence gaps instead of +1, issue #84), and one combined deviation on `IDS/SEN/HDE/BV-02-C` for pattern 11 (no basal profile time-block-changed event is exported, issue #86) and pattern 12 (Total Daily Insulin Delivery does not set Date Time Changed Warning after the clock change, issue #88). The same case starts from the fresh pump's single boot Reference Time record because deletion is unsupported; the test verifies the controlled baseline and filters each pattern after it, recorded separately from the known deviations. These are listed in `applicability.yaml`; the CTS and IDS deviations are also in `deviations.yaml`.

All 14 `KNOWN_DEVIATION` cases remain unresolved and all 11 linked issues are open: [#74](https://github.com/jbr7rr/insuBox/issues/74), [#75](https://github.com/jbr7rr/insuBox/issues/75), [#76](https://github.com/jbr7rr/insuBox/issues/76), [#78](https://github.com/jbr7rr/insuBox/issues/78), [#79](https://github.com/jbr7rr/insuBox/issues/79), [#81](https://github.com/jbr7rr/insuBox/issues/81), [#83](https://github.com/jbr7rr/insuBox/issues/83), [#84](https://github.com/jbr7rr/insuBox/issues/84), [#86](https://github.com/jbr7rr/insuBox/issues/86), [#88](https://github.com/jbr7rr/insuBox/issues/88), and [`insubox-dhf#23`](https://github.com/jbr7rr/insubox-dhf/issues/23). `deviations.yaml` has 15 reviewed entries for the 14 cases: `IDS/SEN/RAR/BV-01-C` has two failing sequence-filter variants, and `IDS/SEN/HDE/BV-02-C` has one combined entry so fixing either defect remains visible. No deviation is accepted as a pass.

The six reviewed CTS deviations are recorded in `deviations.yaml`: `CTS/SR/CCR/BV-01-C` returns UTC instead of the local device time required by CTS 1.1 §3.1.1, `CTS/SR/CCW/BI-01-C` and `BI-02-C` return ATT `0xFF` instead of `0x80` for illegal writes, and `CTS/SR/CSP/BV-02-C` to `BV-04-C` send no Current Time notifications because `bt_cts.cpp` has no notification path. `CTS/SR/CSP/BV-05-C` and `BV-06-C` remain not applicable: the Reference Time Update service and its Get Reference Update command are absent, and no external reference time update source is implemented.

Eight IDS deviation cases are recorded: `IDS/SEN/SGGIT/CHA/BV-11-C` reports `IDD Features` with properties `0x02` instead of `0x22` (Read, Indicate) and no CCCD because the characteristic is Read-only while its value can change across firmware updates; `IDS/SEN/RCP/BV-01-C` clears the `IDD Status Changed` flags on Reset Status and indicates only the control-point response without the preceding updated `IDD Status Changed` indication required by IDS.TS.p1 §4.6 (the indication is optional in IDS 1.0.1 §3.6.2.1); `IDS/SEN/CCP/BV-01-C` sends the Set Therapy Control State response indication before the IDD Status Run indication (issue #81); `IDS/SEN/CCP/BV-02-C` refuses Set Flight Mode with Op Code not supported instead of Success (insubox-dhf#23); `IDS/SEN/CCP/BV-26-C` returns Procedure not applicable `0x74` instead of Reset Template Status Response `0x1221` because the single basal profile template is always active (issue #83); the supported sequence-filter variants of `IDS/SEN/RAR/BV-01-C` and `IDS/SEN/HDE/BV-01-C` send history records with Sequence Number gaps between pump entries instead of incrementing by 1 because each entry reserves four numbers (issue #84); `IDS/SEN/HDE/BV-02-C` has one combined reviewed deviation covering two mismatches so fixing either stays visible: pattern 11 exports Delivered Basal Rate Changed but no Basal Rate Profile Template Time Block Changed event on basal profile writes (issue #86), and pattern 12 emits Total Daily Insulin Delivery with Flags `0x00` instead of setting Date Time Changed Warning after a clock change (issue #88). `IDS/SEN/SGGIT/ISFC/BV-12-C` is blocked until a feature-change Upper Tester control and the `IDD Features` indication exist.

The simulated phone controller synthesizes the scan response exchange with the pump, so the IUT's scan request and scan response cannot be observed on `native_sim`. `IDP/SEN/IDSA/BV-02-C` and `BV-03-C` are therefore `BLOCKED` on `native_sim` and their complete verdict is reserved for the bench. On `native_sim` they still check that the name and appearance are in only one of the two packets, and then skip. The BAS notification cases that change the battery level are `virtual_only` and `BLOCKED` on hardware targets until a documented bench procedure can control and observe the measured battery level; the battery level GGIT case uses the measured level on hardware. The IDS Status Reader cases and the IDS Command Control Point delivery cases that prime the pump or deliver/cancel a bolus or TBR through the simulated test shell are `virtual_only` and `BLOCKED` on hardware targets until a documented bench procedure exists. The RACP and History Data cases that need generated history (`RAN/BV-01-C`, `RAR/BV-01-C`, `RAA/BV-01-C`, `RAE/BI-04-C`, `HDE/BV-01-C`, `HDE/BV-02-C`) and the `CBE/BI-02-C`/`BI-03-C` cases that prime the pump or create records are likewise `virtual_only` and `BLOCKED` on hardware targets; the remaining RACP and general error cases run against the existing history.

## Blocked cases

The 6 globally blocked cases are applicable under the ICS/IXIT choices, but their required initial state or test control is unavailable on every target. Each row in `cases.yaml` records the prerequisite and follow-up:

| Case | Missing prerequisite / follow-up |
|---|---|
| `IDS/SEN/SGGIT/ISFC/BV-12-C` | No Upper Tester control can change `IDD Features`; requires feature-change control and the `IDD Features` indication (issue #78). |
| `IDS/SEN/RCPE/BI-03-C` | Requires zero active profile templates; the pump always has one configured template and has no control to remove it. |
| `IDS/SEN/CCPE/BI-05-C` | Requires more than one basal rate profile template; add support or a documented test state for a second template. |
| `IDS/SEN/CBE/BI-04-C` | Requires a configurable, unconfigured template; add support or a test-only state (issue #83). |
| `IDS/SEN/CCP/BV-28-C` | Requires a configured but inactive template; add a documented inactive state. |
| `IDS/SEN/CCPE/BI-08-C` | Requires two templates in different configuration states and no active template; add support or a documented test state. |

Two additional cases are blocked only on `native_sim`:

- `IDP/SEN/IDSA/BV-02-C` and `IDP/SEN/IDSA/BV-03-C` — the simulated controller synthesizes the scan-response exchange, so the IUT scan request and scan response cannot be observed. They run the single-packet layout checks and skip; the complete verdict requires the bench with a real controller.

The following 24 cases are `virtual_only` and blocked on `hardware`, `hardware_v0_2` and `hardware_v0_3` until a documented bench procedure provides motor, reservoir and battery control:

- BAS (3): `BAS/SR/CON/BV-01-C`, `BAS/SR/CN/BV-01-C`, `BAS/SR/CN/BV-21-C`.
- IDS Status Reader / Command Control Point (13): `IDS/SEN/RCP/BV-02-C`, `IDS/SEN/RCP/BV-04-C`, `IDS/SEN/RCP/BV-05-C`, `IDS/SEN/RCP/BV-06-C`, `IDS/SEN/RCP/BV-07-C`, `IDS/SEN/RCP/BV-09-C`, `IDS/SEN/RCPE/BI-02-C`, `IDS/SEN/CCP/BV-01-C`, `IDS/SEN/CCP/BV-14-C`, `IDS/SEN/CCP/BV-16-C`, `IDS/SEN/CCP/BV-19-C`, `IDS/SEN/CCP/BV-21-C`, `IDS/SEN/CCPE/BI-07-C`.
- IDS RACP / History Data / general errors (8): `IDS/SEN/RAN/BV-01-C`, `IDS/SEN/RAR/BV-01-C`, `IDS/SEN/RAA/BV-01-C`, `IDS/SEN/RAE/BI-04-C`, `IDS/SEN/CBE/BI-02-C`, `IDS/SEN/CBE/BI-03-C`, `IDS/SEN/HDE/BV-01-C`, `IDS/SEN/HDE/BV-02-C`.

No blocked case counts as a pass. These global, `native_sim`-only and hardware-only blocks total 6 + 2 + 24 and keep `full_coverage` `false` even when CI is green.

Known variants and loops are in `cases.yaml`: `IDS/SEN/CCPE/BI-02-C`, `BI-03-C` and `BI-06-C` use independent parameter variants for each Test Pattern in Tables 4.17, 4.18 and 4.20. `IDS/SEN/RAN/BV-01-C` and `IDS/SEN/RAR/BV-01-C` each require all 18 operator/filter combinations from Table 4.21, including unsupported combinations. `IDS/SEN/HDE/BV-02-C` lists all 26 ordered Table 4.22 patterns, with only `supported` entries and required pattern 11 executed; the combined pattern 11 and pattern 12 mismatch is one reviewed known deviation. Variant and ordered entries may be plain strings or mappings with `id`, `support` (`supported`, `not_supported`, `pending`), optional `note` and optional `required`. Support values record current firmware evidence; the IDS `8/x` event-type choices are mapped. A `support: pending` entry is rejected once the case disposition is no longer `PENDING`.

## Files

| File | Purpose |
|---|---|
| `applicability.yaml` | Roles, ICS choices, IXIT values, pending applicability decisions and target capabilities. |
| `cases.yaml` | Full case inventory: ID, revision, reference, condition, disposition, variants, ordered steps, prerequisites and exclusion reason. |
| `deviations.yaml` | Reviewed target-specific mismatches with assertion message and failure location matching. |
| `mapping.py` | Inventory, collection and result validators. |
| `recording.py` | Ordered step collection and JSON report writer. |
| `conftest.py` | Shared BLE fixtures, result capture and session checks. |
| `test_mapping.py` | Real inventory checks and checker self-tests. |
| `test_dis.py` | DIS Device Information Service GGIT cases. |
| `test_bas.py` | BAS Battery Service GGIT and notification cases. |
| `test_cts.py` | CTS Current Time Service GGIT, read, configure, write and service-procedure cases. |
| `test_ids_gatt.py` | IDS service/characteristic GGIT, configure, read and Features indication cases. |
| `test_ids_status_reader.py` | IDS IDD Status Reader Control Point procedures and errors. |
| `test_ids_command.py` | IDS IDD Command Control Point procedures and command errors. |
| `test_ids_history.py` | IDS IDD Record Access Control Point procedures, History Data cases and errors. |
| `test_ids_common_errors.py` | IDS general error handling cases for Command CP and RACP. |
| `test_idp.py` | IDP Sensor Role advertising cases and advertising-layout helper checks. |
| `test_phone.py` | Simulated controller scan-response checks. |
| `test_ggit.py` | Shared GGIT helper tests for UUID width, read skipping and read consistency. |
| `../ble_common/ggit.py` | Shared GATT.TS.p26 §6.3 server test procedures. |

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

Build and flash the board-specific test image using the commands in [`tests/ble_e2e/README.md`](../ble_e2e/README.md#hardware). The v0.3 target uses MCUboot sysbuild:

```bash
west build -d build_v03_e2e -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG="hw_insubox_headless.conf;shell.conf;$PWD/tests/ble_test.conf"
west flash -d build_v03_e2e
```

`v0.3` HIL bring-up is still pending; first flash uses SWD as shown, subsequent updates use USB-C DFU. Validate the board, shell port and flash steps before recording v0.3 bench evidence.

```bash
.venv-e2e/bin/pytest tests/ble_conformance \
  --pump-port /dev/ttyACM2 --phone-hci serial:/dev/ttyACM0,1000000,rtscts \
  --target hardware_v0_3 \
  --basetemp=ble-bench-conformance-out \
  --junitxml=ble-bench-conformance.xml \
  --conformance-report=ble-bench-conformance-results.json
```

`--target` must match the transport. Virtual targets such as `native_sim` reject hardware options. Hardware targets (`hardware`, `hardware_v0_2`, `hardware_v0_3`) require both `--pump-port` and `--phone-hci`. Mismatches fail before test execution. Use a fresh `--basetemp` directory or archive the previous `ble-bench-conformance-out` before a rerun; pytest clears it. Keep it separate from the E2E basetemp directory (`ble-bench-e2e-out`) so one suite cannot delete the other's logs.

Tests can remove bonds, change settings and actuate the pump. Use a dedicated pump disconnected from any person. Never use `tests/ble_test.conf` on a worn pump.

## Adding a test case

1. Change the row in `cases.yaml` from `PENDING` to its expected disposition. Fill `variants` or `ordered` when the procedure has independent variants or an ordered loop. Use `target_dispositions` for target-specific expectations. A `BLOCKED` disposition (global or target override) needs `blocked_prerequisite` and `blocked_follow_up`.
2. Add one pytest function named from the full TC ID, for example `test_IDS_SEN_RCP_BV_01_C`. Add `@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")`. Put setup, procedure and verdict in the test body in the TS order. Cite the pinned revision, section or table, and one original line for the verdict.
3. For independent variants, use pytest parameters with a marker on each parameter, for example `pytest.param(..., id="v", marks=pytest.mark.tc("TC/ID", variant="v"))`. Variant IDs must match `cases.yaml`.
4. For a prescribed ordered loop, call `record_step("step-id")` from `recording` for each iteration and list the same IDs in `ordered`. A result must cover the full order.
5. For an expected mismatch, add a reviewed entry to `deviations.yaml`. `match` must match the assertion message and `location` must match `relative/path:line` of the failing assertion frame. Only an `AssertionError` in the `call` stage of the matching test case, variant and target is converted to xfailed. Fixture errors, setup or teardown failures, other exceptions, other variants and unrelated assertions still fail. Ordered cases also need `ordered_step` or `ordered_prefix` to bind the deviation to the reviewed iteration. In an ordered test, a matched deviation may stop after a correct prefix; remaining steps count as unexecuted. A documented `BLOCKED` skip before the first step is accepted and counts all required steps as unexecuted.
6. Run the suite. The mapping checker rejects unknown IDs, duplicate owners or variants, missing or extra required variants, conflicting dispositions, unexplained exclusions, missing ordered steps and result mismatches.

## Result report

CI writes `ble-conformance-results.json`. The report records the target, whether arguments filtered the run, each executed case with variant/outcome/steps, skip reason and failure details, a summary and any validation errors. A reviewed deviation is reported as xfailed in pytest, while the JSON preserves `outcome: failed`, increments `known_deviations` and keeps `full_coverage: false`. A filtered local run sets `filtered: true`, skips completeness checks in collection validation, and never publishes `full_coverage: true`. `BLOCKED` cases may omit results, or record a skipped result with a reason; they require recorded prerequisite and follow-up fields. An ordered `BLOCKED` skip with an empty recorded prefix is valid and reports its required steps as unexecuted.

The `ble-e2e-tests` and `ble-conformance-tests` CI jobs build the shared BLE test image and run independently. Each job uploads its result set on every outcome.

## Evidence and bench status

### Evidence locations

| Evidence | Location |
|---|---|
| Case inventory, dispositions, variants, ordered steps, blocked prerequisites and follow-ups | `tests/ble_conformance/cases.yaml` |
| Roles, ICS/IXIT choices, assumptions, target matrix and firmware evidence | `tests/ble_conformance/applicability.yaml` |
| Reviewed mismatches with assertion match, location, issue link and ordered prefix | `tests/ble_conformance/deviations.yaml` |
| Mapping/result validation and self-tests | `tests/ble_conformance/mapping.py`, `tests/ble_conformance/test_mapping.py` |
| `native_sim` conformance CI run | Job `ble-conformance-tests`; artifact `ble-conformance-results` (`ble-conformance-results.json`, `ble-conformance.xml`, `ble-conformance-out/**/pump.log`, retained 14 days) |
| `native_sim` E2E CI run | Job `ble-e2e-tests`; artifact `ble-e2e-results` (`ble-e2e.xml`, `ble-e2e-out/**/pump.log`, retained 5 days) and [`tests/ble_e2e/README.md`](../ble_e2e/README.md) |
| Product behavior and verification plan | [`doc/ble_interface_spec.md`](../../doc/ble_interface_spec.md) and [`doc/test_plan.md`](../../doc/test_plan.md) §2.4 |

Formal verification records, requirements traceability and bench sign-off are kept in the external DHF; private SIG content and private DHF identifiers are not copied into this repository.

### Bench run status

**No physical bench run has been recorded for this conformance suite.** The hardware rows in the target table are expected dispositions, not executed evidence. `native_sim` CI results are engineering pre-compliance evidence only and cannot close hardware-only cases, formal verification or clinical requirements.

### Bench run procedure (pending)

1. Use a dedicated InsuBox v0.2 or v0.3 with no patient connection, flashed with the board-specific test build from [`tests/ble_e2e/README.md`](../ble_e2e/README.md#hardware) (`hw_insubox_headless.conf;shell.conf;tests/ble_test.conf`). Never use the test overlay on a worn pump, and keep shell/debug facilities out of clinical builds. The current hardware run skips pump-delivery and battery-change cases (`virtual_only`); do not enable those cases on hardware until their reviewed bench procedures exist. When they are enabled, use a primed reservoir with test fluid, route the outlet to a collection vessel, and run one test at a time.
2. Connect the pump serial port and HCI devkit. The conformance suite needs one `--phone-hci`; the E2E suite needs a second adapter for the three `two_phones` tests. Use the target name that matches the board (`hardware_v0_2` or `hardware_v0_3`). Validate the serial port and shell connection before starting the run.
3. Record the run metadata before testing: date and operator, pump serial and board, firmware commit SHA, test suite commit SHA, build configuration and overlay paths, Bumble requirement hash/version, HCI adapter model/firmware/serial, exact command line, and any shortened timeouts or changed test controls.
4. Set `BUMBLE_SNOOPER` before each pytest invocation so the HCI transport writes protocol traces, for example:
   ```bash
   mkdir -p ble-bench-traces
   BUMBLE_SNOOPER='btsnoop:file:'"$PWD"'/ble-bench-traces/ble-bench-{now:%Y%m%d-%H%M%S-%f}-{pid}-{instance}.btsnoop' \
     .venv-e2e/bin/pytest tests/ble_conformance \
       --pump-port /dev/ttyACM2 --phone-hci serial:/dev/ttyACM0,1000000,rtscts \
       --target hardware_v0_2 \
       --basetemp=ble-bench-conformance-out \
       --junitxml=ble-bench-conformance.xml \
       --conformance-report=ble-bench-conformance-results.json
   ```
   Run the E2E suite serially on the same pump with its own fresh basetemp (`ble-bench-e2e-out`) and JUnit XML, keeping the conformance basetemp separate. Archive or remove old output directories before a rerun; pytest clears the basetemp directory. Keep the generated JSON, JUnit XML, per-test `pump.log`, serial console log and HCI `btsnoop` traces. Verify the trace files exist and are non-empty; if a required trace cannot be captured, record the reason and mark the bench evidence package incomplete until it is resolved. Do not commit raw bench logs unless the evidence policy permits it.
5. Record separate counts for passed, failed, reviewed known deviations, blocked, skipped and not-applicable cases, including the `virtual_only` skips and target-specific blocks. List every per-TC observation and attach the run to the external DHF verification record.
6. Complete the manual follow-ups before claiming hardware coverage: run `IDP/SEN/IDSA/BV-02-C` and `BV-03-C` over the air with a real controller; test BAS with a programmable PSU/battery simulator that exercises the ADC → `PowerService` → BAS path; add reviewed bench procedures and test-only controls for the globally blocked and `virtual_only` IDS/BAS cases; and measure real RF/link timing, motor/reservoir behavior, sleep/wake power and power-cut latency separately. Update target dispositions and `applicability.yaml` only after reviewed evidence, and remove a deviation entry only when the fixed case passes in CI.
