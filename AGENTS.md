# AGENTS.md — InsuBox APS Firmware

## Communication

- Be concise, critical, and direct.
- Do not guess when requirements or design points are open — ask.
- Keep each fact in one place: link to docs or specs instead of copying them.

## Project Overview

InsuBox is embedded firmware for an Artificial Pancreas System (APS) targeting vanilla Zephyr RTOS (`v4.5.0`). Supported hardware targets are `insubox_rev_zero` (`ESP32-S3`, `DRV8428`, 2× `TMAG5273`, interim v0.2 bench rig) and `insubox_v0_3` (`Fanstel BM20C` / `nRF54LM20A`, `DRV8426E`, 3× `TMAG5273`, differential buzzer, `BAT_MEAS` SAADC, **968 KiB `slot0` flash budget**). It uses an event-driven, service-oriented C++17 architecture and builds for `native_sim/native/64` for local development and unit testing.

## Architecture

### Service Layer

Core functionality is split into autonomous services instantiated in `app/src/main.cpp`:

- **ControlService** (`include/control/ControlService.h`): Manages BLE companion services (`InsulinDeliveryDevice`/`bt_ids`, `bt_cts`, `bt_bas`)
- **PumpService** (`include/pump/PumpService.h`): Manages insulin therapy, safety limits, active annunciations, alarm audio, and ledger persistence (wraps `IPumpDevice`)
- **PowerService** (`include/power/PowerService.h`): Manages battery status, charger state, and USB wear-interlock events (wraps `IPowerDevice`)
- **HmiService** (`include/hmi/HmiService.h`): Manages display and keypad UI (wraps `IHmiDevice`)
- **DfuService** (`include/dfu/DfuService.h`): Manages HMI-gated USB-C MCUmgr update mode and MCUboot image confirmation
- **ShellService** (`include/shell/ShellService.h`): Dev/bench shell commands (`CONFIG_IB_SHELL=n` in clinical builds)
- **BLEComm** (`include/ble/BLEComm.h`, events in `include/ble/BleServiceMessages.h`): Manages BLE connections, pairing, and bonds (static `BLEComm::init(&eventDispatcher)`, not a service class)

Services must communicate exclusively through `EventDispatcher` — direct service-to-service calls are prohibited.

### Event-Driven Communication

`EventDispatcher` (`include/events/EventDispatcher.h`) is the central coordination bus:

- Events are plain structs defined in the relevant module headers (e.g., `BtBluetoothStateChanged` and `BtPassKeyConfirmRequest` in `include/ble/BleServiceMessages.h`, pump events in `include/pump/PumpServiceMessages.h`).
- Type identity uses the compile-time `EventID<T>` template (no central `Events.h` or `EventType` enum).
- `EventDispatcher::MAX_LISTENERS_PER_EVENT` is currently `8` — update it if more services subscribe to the same event type.

```cpp
// Subscribe to an event
mDispatcher.subscribe<BtBluetoothStateChanged>([&](const auto &event) {
    // Handle event
});

// Publish an event
mDispatcher.dispatch(BtPassKeyConfirmResponse{conn, true});
```

### Kconfig-Based Modularity & Device Abstraction

All libraries are guarded by `CONFIG_IB_*` Kconfig options (see `lib/CMakeLists.txt`):

```cmake
add_subdirectory_ifdef(CONFIG_IB_PUMP pump)
```

Hardware-specific vs. virtual/simulator implementations are selected via Kconfig (e.g., `CONFIG_IB_PUMP_INSUBOX=y` in `app/hw_insubox.conf`). Services expose two constructors so production code resolves the device via Kconfig while unit tests inject mocks:

```cpp
PumpService(EventDispatcher &dispatcher);                           // Kconfig-selected device
PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice);  // Explicit injection (tests)
```

The same pattern applies to `HmiService` (`IHmiDevice`) and `PowerService` (`IPowerDevice`). `ControlService` and `DfuService` use their concrete Zephyr backends directly without an `IDevice` wrapper.

- **Clear separation of concerns (Service vs. Device/Driver)**:
  - **Services** (`PumpService`, `HmiService`, `ControlService`, `PowerService`) stay hardware-agnostic and event/callback-driven — receiving normalized updates via `I*Callback` interfaces and coordinating exclusively through `EventDispatcher`.
  - **Devices / Drivers** (`InsuBox*Device`, concrete drivers) own all hardware- and chemistry-specific logic: Devicetree/GPIO/ADC/PWM/I2C/SPI access, hardware interrupts, polling/sampling schedules, battery OCV/SoC curves, charger pin truth tables, and voltage hysteresis.
- **Avoid unneeded abstractions**:
  - Keep abstractions strictly at real architectural boundaries (Service ↔ `I*Device` / `IStepperDriver` / `IStepTimer`).
  - Do **not** add extra HAL wrapper interfaces around Zephyr C driver APIs (`gpio_*_dt`, `pwm_*_dt`, `adc_*_dt`) solely for unit testing — call Zephyr APIs directly in concrete drivers and mock them in tests with FFF.
  - Reuse existing interface queries (e.g., `IStepperDriver::stepAlignment()`, `ratedVrefDutyPerMille()`) instead of duplicating compile-time defaults across layers.
- **Debug / bench-test Kconfig options**: Any compile-time debug bypass (such as `CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK`) must use the `CONFIG_IB_DEBUG_*` prefix, default to `n`, and emit a CMake build warning when enabled; CI rejects any `CONFIG_IB_DEBUG_*=y` or `CONFIG_IB_SHELL=y` in clinical builds.

## Build System (Zephyr + West)

- **SDK / RTOS**: Vanilla Zephyr `v4.5.0` and GoogleTest (`main`), managed via `west.yml`.
- **Toolchain environment**: Use Python 3.12 and CMake 3.31 (Python 3.14 and CMake 4.x break `west twister`).
- **Custom boards**:
  - `boards/insubox/insubox_v0_3/` (`BM20C` / `nRF54LM20A`, target `insubox_v0_3/nrf54lm20a/cpuapp`)
  - `boards/insubox/insubox_rev_zero/` (`ESP32-S3`, target `insubox_rev_zero/esp32s3/procpu`)

### Standard Commands

```bash
# Build for InsuBox v0.3 hardware (nRF54LM20A)
west build -d build_v03 -b insubox_v0_3/nrf54lm20a/cpuapp app -- -DOVERLAY_CONFIG="hw_insubox.conf"

# Build for InsuBox v0.2 bench rig (ESP32-S3)
west build -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf"

# Build for native simulator (local development)
west build -d build_native -b native_sim/native/64 app -- -DOVERLAY_CONFIG="boards/native_sim.conf"

# Flash and monitor InsuBox hardware
west flash --esp-device=/dev/ttyACM0
west espressif monitor -p /dev/ttyACM0

# Convenience scripts
./run_insubox.sh   # build + flash + monitor
./run_native.sh    # build + run on native_sim (nRF devkit as BLE controller, see --help)
./run_tests.sh     # run unit tests on native_sim with ccache (see --help)
```

### Configuration Layers

- `app/prj.conf`: Base clinical configuration (BLE, NVS/settings, C++17, `CONFIG_IB_*` enables, `WRN`-level logging, `CONFIG_IB_SHELL=n`)
- `app/hw_insubox.conf`: Hardware overlay for `insubox_v0_3` and `insubox_rev_zero` (InsuBox pump/power/HMI drivers, LTO, flash optimizations)
- `app/debug.conf`: Composable debug/diagnostics overlay (`INF` logging, `THREAD_ANALYZER`, `SYS_HEAP_RUNTIME_STATS`; works with or without `app/shell.conf`)
- `app/shell.conf`: Composable dev/bench overlay enabling `CONFIG_IB_SHELL=y` and motor shell commands
- `app/boards/native_sim.conf`: Native simulator overlay (virtual pump/HMI, verbose logs)

## Testing

- **TDD red**: Use TDD red for all code changes — write the failing test first, verify it fails, then make it pass.

Unit tests use **GoogleTest / GMock** executed on `native_sim/native/64` via `./run_tests.sh` (with `ccache` enabled and automatic worktree detection) or **Zephyr Twister** directly:

```bash
# Fast incremental edit/test loop for a single module (builds once into build_tst_<mod>, re-links in seconds)
./run_tests.sh pump
./run_tests.sh -f '*Bolus*' pump

# Run all testcase.yaml scenarios for a single module via Twister (e.g. dfu has multiple scenarios)
./run_tests.sh --twister dfu

# Run all tests via Twister (no coverage)
./run_tests.sh

# Run all tests with gcovr coverage (matches CI)
./run_tests.sh --coverage
```

Underlying `west` commands (if running manually):

```bash
# Full CI-equivalent Twister run with ccache
west twister -T tests -p native_sim/native/64 --coverage --coverage-tool gcovr --coverage-basedir . --clobber-output -x=USE_CCACHE=1

# Fast incremental single-module build + run (prefer ./run_tests.sh, which verifies GTest XML results since native_sim exits 0 on test failures)
west build -d build_tst_pump -b native_sim/native/64 tests/lib/pump -- -DUSE_CCACHE=1
GTEST_FILTER='*Bolus*' ./build_tst_pump/zephyr/zephyr.exe
```

- Tests live in `tests/lib/<module>/` and link `gtest_main` / `gmock_main`.
- Structure unit tests using the Arrange / Act / Assert template (`// arrange`, `// act`, `// assert`).
- Mocks live in `tests/lib/<module>/mocks/` (e.g., `tests/lib/hmi/mocks/`).
- **Mocking Zephyr C APIs with FFF**: Concrete hardware drivers call Zephyr APIs directly and are unit-tested on `native_sim` using `<zephyr/fff.h>`:
  - Put minimal non-inline function declarations in `tests/lib/<module>/fakeInclude/zephyr/drivers/<driver>.h` (added ahead of Zephyr headers via `target_include_directories(app PRIVATE fakeInclude)`).
  - Define FFF fakes (`DECLARE_FAKE_*` / `DEFINE_FAKE_*`) and a `setup()` reset helper in `tests/lib/<module>/mocks/Mock<Driver>.{h,cpp}` (with `DEFINE_FFF_GLOBALS` once per test binary).
  - When a driver reads Devicetree aliases/pins, provide a minimal `board.overlay` in the test directory.
- Standard fixture pattern (see `tests/lib/hmi/tst_HmiService.cpp`):

```cpp
EventDispatcher mEventDispatcher;
MockHmiDevice mMockHmiDevice;
HmiService mHmiService{mEventDispatcher, mMockHmiDevice};
```

## Coding Standards

### Safety-Critical Rules

1. **Bounded loops**: Every loop must have a statically provable upper bound.
2. **No dynamic allocation after init**: Do not use `malloc`/`new` after initialization (heap can be monitored via `CONFIG_SYS_HEAP_RUNTIME_STATS` in `app/debug.conf`).
3. **Function length**: Keep functions to at most 80 lines.
4. **Runtime checks (assertions)**: Include at least 2 runtime checks per function to catch anomalous conditions using explicit `if (...)` checks that log an error and return an error/fallback value (`errno`, `false`, `std::nullopt`). Avoid `__ASSERT` / `assert()` for runtime conditions because they can be disabled in release builds and let errors propagate; use `static_assert` only for compile-time invariants.
5. **Scope minimization**: Declare variables at the smallest possible scope.
6. **Return value & parameter checking**: Always check non-void return values and validate function parameters.
7. **Preprocessor limits**: Restrict preprocessor usage to `#include` and simple macros; avoid token pasting, variadic macros, or recursive macros.
8. **Pointer restrictions**: Maximum one level of pointer dereference; no hidden dereferences in macros or typedefs.
9. **Fail-closed safety interlocks & IRQ precedence**: Safety-critical hardware inputs (e.g., USB wear-interlock, driver `nFAULT`) must fail closed on GPIO/IRQ init or read errors. When sharing a `k_work_delayable` between periodic polling and an IRQ debounce, use `k_work_schedule_for_queue()` for periodic rearms and reserve `k_work_reschedule_for_queue()` for the IRQ so a shorter fault/attach deadline is never postponed.
10. **Range-check before narrowing**: Validate scaled floating-point or unit-to-step conversions in a wider type (`double` / `int64_t`) before narrowing to `int32_t` so overflow cannot wrap past safety caps.
11. **Zephyr `settings` subtree callbacks**: Any `settings_load_subtree_direct()` callback must `return 0` (not `-ENOENT`) for unrelated sibling keys, because Zephyr's NVS backend aborts the walk on any non-zero callback return.

### Style, Naming & Idioms

- **Formatting**: All C/C++ code must be formatted with `clang-format` using `.clang-format` (Allman braces, 4-space indent, 120-column limit). CI enforces formatting.
- **Naming**:
  - `lowerCamelCase`: variables and functions (avoid single-letter variable names except loop indices like `i`)
  - `mLowerCamelCase`: class member variables (e.g., `mDispatcher`, `mPumpDevice`)
  - `UpperCamelCase`: structs, classes, and interfaces (`I`-prefixed for abstract interfaces, e.g., `IPumpDevice`)
  - `MACRO_CASE`: macros and constants (including `constexpr`)
- **Documentation**: Add full Doxygen comments (`@brief`, `@param`, `@return`) to all public functions in headers.
- **Data types**:
  - Use `SFloat` (`include/utils/sfloat.h`) for IEEE-11073 16-bit floating-point values.
  - Use `std::optional<T>` for potentially absent values.
- **Error handling**: C++ exceptions and RTTI are disabled; prefer integer error codes (Zephyr `errno` conventions) and explicit runtime `if` checks with error logging (rather than `__ASSERT`) so checks remain active in release builds.

## Common Workflows

### Adding a New Service

1. Add headers in `include/<module>/` and sources in `lib/<module>/`.
2. Add `lib/<module>/CMakeLists.txt` and `Kconfig` guarded by `CONFIG_IB_<MODULE>`.
3. Register it in `lib/CMakeLists.txt` with `add_subdirectory_ifdef(CONFIG_IB_<MODULE> <module>)` and source its `Kconfig` in the root `Kconfig`.
4. Enable `CONFIG_IB_<MODULE>=y` in `app/prj.conf`.
5. Instantiate and initialize it in `app/src/main.cpp` with `eventDispatcher`.
6. Add unit tests under `tests/lib/<module>/`.

### Updating Dependencies

- Update the revision in `west.yml`, run `west update`, re-apply workspace patches with `west patch apply` (defined in `zephyr/patches.yml`), and verify both `west build` and `west twister -T tests --integration`.

### Writing & Diagrams

- Write all documentation, PR descriptions, and prose in **STE light** (STE-flavored Simplified Technical English).
- Make documents **ADHD-friendly**: lead with the next action and number the steps.
- After editing any `.puml` file under `doc/diagrams/`, re-render it with `plantuml -tsvg doc/diagrams/*.puml`.

### Pull Request & Review Conventions

- **Commit messages**: Conventional-commit style (e.g., `fix(pump): ...`), one line, `< 80` characters, imperative, no body.
- **Git safety**: Do not force-push to `dev` or `main`.
- **Agent attribution on PR comments**: Prefix every GitHub PR comment, review summary, and inline review reply with your agent tag (e.g., `[Gemini] `, `[Claude] `) so automated and human feedback stay clearly distinguishable.

### Memory Analysis & Debugging

- **Stack**: Enable `app/debug.conf` (`CONFIG_THREAD_ANALYZER=y`) to report stack usage on target hardware (disabled on `ARCH_POSIX` / `native_sim` and in clinical `app/prj.conf`).
- **Heap**: Enable `app/debug.conf` (`CONFIG_SYS_HEAP_RUNTIME_STATS=y`) to inspect runtime heap statistics.
- **Serial / GDB**: `west espressif monitor -p /dev/ttyACM0`, `west debug`, or `./run_native.sh` for local runs.

## Key Reference Files

- **Entry point & architecture**: `app/src/main.cpp`, `include/events/EventDispatcher.h`, `doc/architecture.md`, `doc/roadmap.md`, `doc/test_plan.md`, `doc/ble_interface_spec.md`
- **Build & manifest**: `west.yml`, `CMakeLists.txt`, `Kconfig`, `app/CMakeLists.txt`, `app/prj.conf`
- **Board definitions**: `boards/insubox/insubox_v0_3/`, `boards/insubox/insubox_rev_zero/`
- **CI & style**: `.github/workflows/test_and_build.yml`, `.clang-format`, `CONTRIBUTING.md`
