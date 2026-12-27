# InsuBox Firmware

Embedded firmware for the **InsuBox** open-source Artificial Pancreas System (APS) / insulin pump, built on vanilla **Zephyr RTOS (`v4.5.0`)** in C++17.

> **Disclaimer:** **This project is for educational and research purposes only. It is not an approved medical device and must not be used to make medical decisions or administer insulin therapy.** The author and contributors provide this software in good faith with no warranties regarding safety, reliability, or accuracy. Any use is strictly at your own risk.

---

## Companion Hardware Repositories

- **Electronics / PCBs (`v0.3` `nRF54LM20A` + `DRV8426E` + 3× `TMAG5273`):** `jbr7rr/insubox-pcb` *(To be released)*
- **Mechanical Housing (FreeCAD / PETG):** [jbr7rr/InsuBoxPump](https://github.com/jbr7rr/InsuBoxPump)

---

## Documentation

- [Firmware Architecture](doc/architecture.md) — peer-service `EventDispatcher` design, two-tier safety core, and board targets
- [Firmware Roadmap](doc/roadmap.md) — criticality-first phased development plan
- [USB-C Firmware Updates](doc/usb_dfu.md) — MCUboot dual-slot signing, HMI-gated USB-C MCUmgr, and `dfu-util` recovery
- [BLE Interface Specification](doc/ble_interface_spec.md) — Bluetooth SIG IDS/CTS/DIS/BAS + custom IDAS & Settings services
- [Software Test Plan](doc/test_plan.md) — IEC 62304-aligned unit testing, coverage targets, and CI gates
- [Contributing Guide](CONTRIBUTING.md) — coding rules, AI contribution policy, and PR checklist
- [Generated Doxygen API Docs](https://jbr7rr.github.io/insuBox/)

---

## Quickstart (Zephyr `v4.5.0`)

### 1. Initialize Workspace

Install the [Zephyr SDK](https://docs.zephyrproject.org/latest/develop/getting_started/index.html) and `west`, then initialize a workspace around this repository:

```bash
mkdir insubox-ws && cd insubox-ws
git clone https://github.com/jbr7rr/insuBox.git
cd insuBox
west init -l .
west update
west patch apply
west blobs fetch hal_espressif
```

### 2. Run Unit Tests (`native_sim`)

```bash
# Run full GTest/GMock suite via Twister
west twister -T tests --integration --clobber-output

# Run with gcovr line & branch coverage report
west twister -T tests -p native_sim/native/64 --coverage --coverage-tool gcovr --coverage-basedir . --clobber-output
```

### 3. Build Application

```bash
# Native simulator (local development)
west build -d build_native -b native_sim/native/64 app -- -DOVERLAY_CONFIG="boards/native_sim.conf"

# Hardware target (v0.3 — BM20C / nRF54LM20A with MCUboot dual-slot sysbuild)
west build -d build_v03 -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf"

# Hardware target (interim rev_zero bench rig — ESP32-S3)
west build -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf"

# Add dev/bench shell overlay (never enabled in clinical/release builds)
west build -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf;shell.conf"
```

---

## Contributing & Support

Contributions are welcome — please read [CONTRIBUTING.md](CONTRIBUTING.md) first (including our safety-critical coding standards and AI-assisted contribution policy).

If you find InsuBox useful and want to support its development, consider buying me a hypo snack:

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/R6R01AM7MR)
