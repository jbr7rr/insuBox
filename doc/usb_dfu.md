# USB-C Firmware Updates & MCUboot (`insubox_v0_3`)

InsuBox `v0.3` (`BM20C` / `nRF54LM20A`) uses Zephyr `sysbuild` with **MCUboot** in dual-slot swap mode (`slot0` + `slot1` + dedicated NVS `storage_partition`) and **ECDSA-P256** image signing.

## 1. Two-Tier Signing Key Model

MCUboot compiles the **public** verification key into the bootloader binary. No release private key is committed to this repository, and CI never publishes pre-compiled flashable firmware binaries.

| Environment | Signing Key | Initial Bootloader Flash | Subsequent Updates |
|---|---|---|---|
| **Devkit / bench** | Zephyr built-in public dev key (`bootloader/mcuboot/root-ec-p256.pem`) | Pre-flashed MCUboot only (no pump application) | `west build --sysbuild` → USB-C (`dfu-util` or `mcumgr`), no SWD probe required |
| **Controlled / personal unit** | Builder-generated private ECDSA-P256 key (`*.pem`, git-ignored) | SWD once with `-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=...` | USB-C only; images signed with the public dev key are rejected |

### Generating Your Own Signing Key (Required for Controlled / Personal Units)

```bash
python3 ../bootloader/mcuboot/scripts/imgtool.py keygen -k ~/insubox-signing-key.pem -t ecdsa-p256
chmod 600 ~/insubox-signing-key.pem
```

Keep the private key offline and never commit it to git (`*.pem` is in `.gitignore`).

## 2. Building with `sysbuild`

### Clinical Build (Default — USB MCUmgr Disabled Until HMI Confirmation)

```bash
# Devkit / bench build (uses Zephyr public dev key; emits loud CMake warning)
west build -d build_v03 -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG=hw_insubox.conf

# Controlled / personal build with your own private ECDSA-P256 key
west build -d build_v03 -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG=hw_insubox.conf \
  -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=/path/to/insubox-signing-key.pem
```

### Bench Auto-DFU Build (Debug Only — Blocked in Clinical CI)

For rapid bench iteration without clicking through the HMI menu on every flash:

```bash
west build -d build_v03 -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG=hw_insubox.conf \
  -DCONFIG_IB_DEBUG_USB_DFU_AUTO=y
```

The signed application binary is generated at `build_v03/app/zephyr/zephyr.signed.bin`.

## 3. Initial Flash (SWD — Controlled Units or Blank Boards)

Flash both MCUboot and the signed application once over SWD:

```bash
west flash -d build_v03
```

To pre-flash a **devkit** with MCUboot only (no application, so it drops directly into USB DFU on first plug-in):

```bash
west flash -d build_v03 --domain mcuboot
```

## 4. Normal USB-C Update (In-App Dual-Slot MCUmgr)

1. Connect the pump to your computer over USB-C (the `HAZ-010` USB wear-interlock blocks therapy automatically; `DfuService` refuses update mode unless USB-C is connected and pump state is idle or fault-locked).
2. On the pump HMI, confirm **Update Mode** *(HMI Settings menu entry is tracked in the upcoming HMI Settings PR; on shell builds use `ib dispatch EnterUpdateModeRequest`, or use Section 5 MCUboot button-hold recovery)*:
3. Upload the signed image to `slot1`, mark it for test, and reboot:

```bash
# Example using smpmgr (pip install smpmgr) or mcumgr
smpmgr --port /dev/ttyACM0 image upload build_v03/app/zephyr/zephyr.signed.bin
smpmgr --port /dev/ttyACM0 image state-read
# Copy the slot-1 hash from state-read and mark it for test (NOT permanent):
smpmgr --port /dev/ttyACM0 image state-write --hash <SLOT1_HASH>
smpmgr --port /dev/ttyACM0 os reset
```

On boot, `main()` runs `Watchdog::init()`, `pumpService.init()`, and `powerService.init()`, then calls `dfuService.confirmBootImage()`. If the new image crashes or watchdog-resets before confirmation, MCUboot **automatically rolls back** to the previous known-good image. All NVS data in `storage_partition` (`ib`, `ibp`, `ibs`, `ibd`) is preserved.

### Update From Firmware Without Storage Checksums

Firmware with ledger version 3 cannot use the ledger, calibration, and plunger position of older firmware. There is no migration before the first released baseline. Bluetooth bonds stay valid. After this update, delivery is blocked. Do these steps:

1. Remove the reservoir and disconnect the infusion set.
2. Select **Reset Storage Fault** and confirm. The history is erased and the limits become the `CHILD` limits.
3. Set the time zone, the safety limits, and the basal profile again.
4. Retract the plunger and calibrate the sensor.
5. Install the reservoir, prime, and resume therapy.

## 5. Unbrick / Devkit First-Flash Recovery (MCUboot USB DFU)

If `slot0` is empty (fresh devkit) or an application cannot enter Update Mode:

1. Hold the **Enter** button (`S1`) for at least **1.5 seconds** while powering on or resetting the pump over USB-C.
2. The bootloader enumerates as `InsuBox DFU` (USB DFU class).
3. Flash the signed image with `dfu-util`:

```bash
dfu-util -d 2fe3:ffff -a 0 -D build_v03/app/zephyr/zephyr.signed.bin
```

4. Reset the pump to boot the newly flashed image.
