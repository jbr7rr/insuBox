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

| Disposition | Meaning |
|---|---|
| `PASS` | Executable conformance test implemented for the listed variants. |
| `KNOWN_DEVIATION` | Reviewed mismatch; reported as unresolved conformance. |
| `PENDING` | Applicable work is tracked but not implemented yet. |
| `NOT_APPLICABLE` | Excluded by an implemented-role or ICS condition, with a recorded reason. |
| `BLOCKED` | Applicable case whose required prerequisite or instrumentation is unavailable. |

### Cases by service

| Service | Total | PASS | KNOWN_DEVIATION | BLOCKED | NOT_APPLICABLE | PENDING |
|---|---:|---:|---:|---:|---:|---:|
| DIS | 13 | 6 | 0 | 0 | 7 | 0 |
| BAS | 138 | 5 | 0 | 0 | 133 | 0 |
| IDP | 141 | 3 | 0 | 0 | 138 | 0 |
| CTS | 21 | 14 | 0 | 0 | 7 | 0 |
| IDS | 101 | 68 | 1 | 4 | 28 | 0 |
| **Total** | **414** | **96** | **1** | **4** | **313** | **0** |

### Cases by target

Target counts apply the overrides in `applicability.yaml` and `cases.yaml`.

| Target | Recorded run | Total | PASS | KNOWN_DEVIATION | BLOCKED | NOT_APPLICABLE | PENDING |
|---|---|---:|---:|---:|---:|---:|---:|
| `native_sim` | CI and local | 414 | 98 | 1 | 2 | 313 | 0 |
| `hardware` | Bench pending | 414 | 76 | 1 | 24 | 313 | 0 |
| `hardware_v0_2` | Bench pending | 414 | 76 | 1 | 24 | 313 | 0 |
| `hardware_v0_3` | Bench pending | 414 | 76 | 1 | 24 | 313 | 0 |

`native_sim` has two blocked IDP scan-response cases. Hardware targets add 24 `virtual_only` blocked cases. Only `native_sim` has recorded results in this repository; the hardware rows are expected target dispositions.

The local `native_sim` report recorded 140 passed variant rows, one reviewed deviation, and two skipped rows. It reported no missing results, unexecuted steps, or validation errors. The report keeps `full_coverage` set to `false` while the deviation, target blocks, and four assumed ICS choices remain.

The basal template tests in [`test_ids_command.py`](test_ids_command.py) cover reset of a configured inactive slot (`CCP/BV-26-C`), all three Table 4.19 patterns (`CCPE/BI-05-C`), and rejection of an incomplete profile for an unconfigured slot (`CBE/BI-04-C`).

[`applicability.yaml`](applicability.yaml) records the ICS and IXIT choices, including the four unresolved IDS `4/1..4/4` labels and the initial state of the basal template slots.

[`deviations.yaml`](deviations.yaml) is currently empty (no active conformance deviations). `IDS/SEN/HDE/BV-02-C` uses one boot Reference Time record as its baseline because deletion is unsupported. The test verifies the baseline and filters each pattern after it.

All 14 applicable CTS cases now pass (`#74`, `#75`, and `#76` resolved): `Current Time` exposes local time when a time zone is set (UTC otherwise), illegal writes return ATT `0x80` (Data field ignored), and Current Time notifications are sent with matching adjust-reason bits. `CTS/SR/CSP/BV-05-C` and `BV-06-C` remain not applicable: the Reference Time Update service and its Get Reference Update command are absent, and no external reference time update source is implemented.

The simulated phone controller synthesizes the scan response exchange with the pump, so the IUT's scan request and scan response cannot be observed on `native_sim`. `IDP/SEN/IDSA/BV-02-C` and `BV-03-C` are therefore `BLOCKED` on `native_sim` and their complete verdict is reserved for the bench. On `native_sim` they still check that the name and appearance are in only one of the two packets, and then skip. The BAS notification cases that change the battery level are `virtual_only` and `BLOCKED` on hardware targets until a documented bench procedure can control and observe the measured battery level; the battery level GGIT case uses the measured level on hardware. The IDS Status Reader cases and the IDS Command Control Point delivery cases that prime the pump or deliver/cancel a bolus or TBR through the simulated test shell are `virtual_only` and `BLOCKED` on hardware targets until a documented bench procedure exists. The RACP and History Data cases that need generated history (`RAN/BV-01-C`, `RAR/BV-01-C`, `RAA/BV-01-C`, `RAE/BI-04-C`, `HDE/BV-01-C`, `HDE/BV-02-C`) and the `CBE/BI-02-C`/`BI-03-C` cases that prime the pump or create records are likewise `virtual_only` and `BLOCKED` on hardware targets; the remaining RACP and general error cases run against the existing history.

## Blocked cases

No cases are blocked globally. `IDD Features` indications across bonded reconnect (including reboot with persisted confirmed value) are enabled in all builds; `SetIddFeaturesOverride` (`CONFIG_IB_SHELL`, excluded from clinical builds) drives `IDS/SEN/SGGIT/ISFC/BV-12-C`. `ClearActiveBasalTemplate` clears the active basal template in `STOP` for `IDS/SEN/RCPE/BI-03-C`, `IDS/SEN/CCP/BV-28-C`, and `IDS/SEN/CCPE/BI-08-C`.

Two cases are blocked only on `native_sim`:

- `IDP/SEN/IDSA/BV-02-C` and `IDP/SEN/IDSA/BV-03-C` — the simulated controller synthesizes the scan-response exchange, so the IUT scan request and scan response cannot be observed. They run the single-packet layout checks and skip; the complete verdict requires the bench with a real controller.

The following 24 cases are `virtual_only` and blocked on `hardware`, `hardware_v0_2` and `hardware_v0_3` until a documented bench procedure provides motor, reservoir and battery control:

- BAS (3): `BAS/SR/CON/BV-01-C`, `BAS/SR/CN/BV-01-C`, `BAS/SR/CN/BV-21-C`.
- IDS Status Reader / Command Control Point (13): `IDS/SEN/RCP/BV-02-C`, `IDS/SEN/RCP/BV-04-C`, `IDS/SEN/RCP/BV-05-C`, `IDS/SEN/RCP/BV-06-C`, `IDS/SEN/RCP/BV-07-C`, `IDS/SEN/RCP/BV-09-C`, `IDS/SEN/RCPE/BI-02-C`, `IDS/SEN/CCP/BV-01-C`, `IDS/SEN/CCP/BV-14-C`, `IDS/SEN/CCP/BV-16-C`, `IDS/SEN/CCP/BV-19-C`, `IDS/SEN/CCP/BV-21-C`, `IDS/SEN/CCPE/BI-07-C`.
- IDS RACP / History Data / general errors (8): `IDS/SEN/RAN/BV-01-C`, `IDS/SEN/RAR/BV-01-C`, `IDS/SEN/RAA/BV-01-C`, `IDS/SEN/RAE/BI-04-C`, `IDS/SEN/CBE/BI-02-C`, `IDS/SEN/CBE/BI-03-C`, `IDS/SEN/HDE/BV-01-C`, `IDS/SEN/HDE/BV-02-C`.

Known variants and loops are in `cases.yaml`: the command tests use independent variants for the patterns in Tables 4.17–4.20. `IDS/SEN/RAN/BV-01-C` and `IDS/SEN/RAR/BV-01-C` each require all 18 operator/filter combinations from Table 4.21, including unsupported combinations. `IDS/SEN/HDE/BV-02-C` lists all 26 ordered Table 4.22 patterns and runs the supported entries. Variant and ordered entries may be plain strings or mappings with `id`, `support` (`supported`, `not_supported`, `pending`), optional `note` and optional `required`. Support values record current firmware evidence; the IDS `8/x` event-type choices are mapped. A `support: pending` entry is rejected once the case disposition is no longer `PENDING`.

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

`--target` must match the transport. Virtual targets such as `native_sim` reject hardware options. Hardware targets (`hardware`, `hardware_v0_2`, `hardware_v0_3`) require both `--pump-port` and `--phone-hci`. For an over-the-air bench build using `tests/ble_hw_virtual.conf` (virtual pump, no power or HMI hardware), pass `--virtual-pump` (which selects `--target hardware_virtual`, verifies `Pump backend: virtual` via `ib status` before running, and runs `virtual_only` cases over real RF). In a shared-board `hardware_virtual` run, `IDS/SEN/HDE/BV-02-C` skips as `BLOCKED` because flash retains history across tests; to run it on hardware, erase the storage partition and execute it standalone with `--virtual-pump --fresh-flash` as separate evidence. Mismatches fail before test execution. Use a fresh `--basetemp` directory or archive the previous `ble-bench-conformance-out` before a rerun; pytest clears it. Keep it separate from the E2E basetemp directory (`ble-bench-e2e-out`) so one suite cannot delete the other's logs.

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

An initial over-the-air `hardware_virtual` bench run on **InsuBox v0.2** (`insubox_rev_zero/esp32s3/procpu`, `f23efc59`, `shell.conf;tests/ble_test.conf;tests/ble_hw_virtual.conf`, Bumble `0.0.236`, nRF HCI `/dev/ttyACM0`, `btsnoop` traces archived outside git) completed on 2027-01-02:

- **Full run (`--virtual-pump`, 23m 38s):** 196 passed, 1 skipped (`IDS/SEN/HDE/BV-02-C`, expected without `--fresh-flash`), 1 xfailed (`IDS/SEN/CCP/BV-02-C`, known deviation), 48 failed.
- **Targeted rerun after `prepare_hardware_pump()` fix (`--virtual-pump`, 11m 25s):** 28 additional passed (`CBE/BI-02-C`, `CBE/BI-03-C`, all 18 `RAN/BV-01-C`, 8 `RAR/BV-01-C`), bringing total unique `hardware_virtual` passes on v0.2 to **224/246**. The remaining 20 failures occurred after a `WARNING_ALARM` latched mid-`RAR/BV-01-C` on the shared board (`still 51, expected 85`).
- **Passed over real RF (including all sim-blocked cases):** `IDP/SEN/IDSA/BV-02-C` and `BV-03-C`, all `BAS` cases (`SER/BV-01-C`, `CHA/BV-13-C`, `CON/BV-01-C`, `CN/BV-01-C`, `CN/BV-21-C`), all `DIS` and `CTS` cases, `IDS/SEN/SGGIT/ISFC/BV-12-C`, `RCPE/BI-03-C`, `CCP/BV-28-C`, `CCPE/BI-08-C`, `CBE/BI-02/03/04-C`, and all 18 `RAN/BV-01-C` variants.
- **Root cause:** Initial 48 failures (and standalone `HDE/BV-02-C --fresh-flash`) stopped in `get_ready()` with `AssertionError: still 51, expected 85` because `SerialPump` did not call `SetClock` (hardware boots with no wall clock) or `ResumeTherapy` (latched `StopTherapy` persisted from `CCPE/BI-08-C` on the shared board). No RF, pairing, or GATT regressions were found.

No real-motor `hardware`, `hardware_v0_2`, or `hardware_v0_3` bench run has been recorded yet. `native_sim` CI results and `hardware_virtual` bench runs are engineering pre-compliance evidence only and cannot close mechanical/ADC hardware cases, formal verification or clinical requirements.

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
