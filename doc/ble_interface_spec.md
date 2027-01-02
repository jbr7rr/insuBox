# InsuBox Bluetooth Interface Specification

> **Disclaimer:** Compatibility with any Bluetooth SIG specification is not formally certified or claimed by this document. This document is an engineering guideline for the InsuBox firmware BLE interface.

## Verification

- Product-level BLE behavior: [`tests/ble_e2e/README.md`](../tests/ble_e2e/README.md).
- SIG service pre-compliance cases, coverage, deviations, blocked cases and evidence: [`tests/ble_conformance/README.md`](../tests/ble_conformance/README.md).
- Overall verification strategy: [`doc/test_plan.md`](test_plan.md) §2.4.

These are engineering checks, not a Bluetooth qualification or clinical verification result.

---

## 1. Overview & Design Principles

- Implement standard Bluetooth SIG services wherever applicable.
- Structure custom services using the same Control Point + Command Data + Status pattern as the Bluetooth SIG Insulin Delivery Service (IDS).
- Enforce **BLE LE Secure Connections with mandatory MITM numeric passkey confirmation** (`CONFIG_BT_SMP_ENFORCE_MITM=y`). All therapy control and configuration characteristics require an encrypted, authenticated bond.

### Phone Access

One phone is bonded at a time. The rules live in `include/ble/BlePairingPolicy.h`:

| Pump state | Advertising | Who may connect |
|---|---|---|
| No phone paired | Off | Nobody |
| Phone paired, not connected | Not discoverable, no name or service UUIDs | Only the bonded phone (controller accept list, checked again by the host) |
| Phone paired and connected | Off | Nobody else |
| Pairing window open (`Menu → Pair phone`, 2 minutes) | Discoverable, with name and services | Any phone, to pair |

- Pairing is refused while the window is closed, also for a phone that lost its bond.
- The phone starts pairing: by itself, or after a protected read is refused. The pump only sends a security request to its bonded phone, and only while the window is closed.
- The current phone stays connected during the window. It is removed only after the new phone has paired.
- A failed pairing or encryption attempt never deletes a bond.
- A link that is not encrypted with an authenticated bond within 60 seconds is closed.
- The pump uses a changing address (Resolvable Private Address, new at least every 15 minutes). Its fixed address is only given to a phone during pairing. A phone that was paired before can still recognise the pump, but cannot connect.

### Bluetooth Device Profile

**Standard Bluetooth SIG Services:**
- [Insulin Delivery Service (IDS)](#2-insulin-delivery-service-ids)
- [Device Information Service (DIS)](#3-device-information-service-dis)
- [Current Time Service (CTS)](#4-current-time-service-cts)
- [Battery Service (BAS)](#5-battery-service-bas)
- [Bond Management Service (BMS)](#6-bond-management-service-bms) *(optional, when multiple bonds are supported)*

**Custom InsuBox Services:**
- [Insulin Delivery Automation Service (IDAS)](#7-insulin-delivery-automation-service-idas)
- [InsuBox Settings Service (ISS)](#8-insubox-settings-service-iss)

---

## 2. Insulin Delivery Service (IDS)

Implements the [Bluetooth Insulin Delivery Service 1.0.1](https://www.bluetooth.com/specifications/specs/insulin-delivery-service-1-0-1/) and [Insulin Delivery Profile 1.0.1](https://www.bluetooth.com/specifications/specs/insulin-delivery-profile-1-0-1/).

Verification: IDS conformance cases in [`test_ids_gatt.py`](../tests/ble_conformance/test_ids_gatt.py), [`test_ids_status_reader.py`](../tests/ble_conformance/test_ids_status_reader.py), [`test_ids_command.py`](../tests/ble_conformance/test_ids_command.py), [`test_ids_history.py`](../tests/ble_conformance/test_ids_history.py) and [`test_ids_common_errors.py`](../tests/ble_conformance/test_ids_common_errors.py); IDP sensor advertising cases in [`test_idp.py`](../tests/ble_conformance/test_idp.py).

- All mandatory IDS characteristics shall be implemented (IDD Status Changed, IDD Status, IDD Annunciation Status, IDD Features, IDD Status Reader Control Point).
- The following optional characteristics shall also be implemented:
  - **IDD Command Control Point** (bolus, temp basal, basal profile, therapy control)
  - **IDD Command Data**
  - **IDD Record Access Control Point (RACP)**
  - **IDD History Data**

### Status (available now)

- **IDD Status:** Therapy Control State is `Stop` whenever something blocks delivery (fault, clock changed or not set, no time zone chosen, USB, not calibrated, reservoir missing, empty or at an unknown level, not primed). `Pause` is never used. An unknown reservoir level is sent as `NaN`.
- **IDD Status Changed:** a flag stays set until the phone resets it with Reset Status.
- **IDD Annunciation Status:** the most serious alarm that is not acknowledged. Acknowledging on the pump or the phone counts for both, and never lifts a delivery block. An Annunciation Instance ID is not reused after a restart. If storage fails at boot, the IDs start at a random number; the alarm is always sent.
- **IDD Features:** basal rate, absolute TBR, fast bolus and bolus activation type. No E2E protection.
- **IDD Status Reader Control Point:** Reset Status, Get Active Bolus IDs, Get Active Bolus Delivery, Get Active Basal Rate Delivery, Get Total Daily Insulin Status (since local midnight) and Get Delivered Insulin (counts up, starts again at 0 after 80,000 IU). The totals answer `Procedure not completed` until the pump has reported them. Everything else answers `Op Code not supported`.
- **IDD Command Control Point:** one request at a time, shared with the other control points. `PumpService` checks every request; the response comes when it has decided. A request that waited more than 10 s in the pump is refused; `Stop` always works at once.
  - **Bolus:** fast bolus only, one at a time, at least 0.05 U. The Bolus Activation Type only decides whether the pump sounds a start tone (not for `Commanded Bolus`), never a safety check. After a lost response, read the Active Bolus IDs and the Delivered Insulin counter before sending a bolus again. While it is not known yet whether the first bolus started, these reads and a new bolus answer `Procedure not completed`: wait and read again.
  - **Temp basal:** absolute rates only. Starting a second one without the Change flag is refused.
  - **Therapy control:** `Stop` and `Run`; `Pause` is refused. `Run` is refused while anything else blocks delivery.
  - **Basal profiles:** three templates, each with up to 24 blocks. The pump starts with template 1 active on fresh storage. A complete write updates only the selected template. A write to the active template takes effect at once. Activate Profile Templates switches to a configured template. Reset Template Status can clear a configured inactive template. An unfinished write is dropped on any other request, error or disconnect.
  - **Basal safety limit:** lowering the limit clamps only the active template and saves the new limit and clamped active template together in one atomic storage write. Inactive templates retain their rates. Activation clamps the selected template to the limit in force at that time and saves the rates and selection together. Repeated limit clamps while the clock is unset or history storage is unavailable coalesce into one complete profile history group for the effective clamped profile once time and history storage are available.
  - **Alarms:** Confirm is the same as acknowledging on the pump. Snooze silences an alarm for 2 minutes; it stays open on the pump screen.
  - **Flight mode:** `Set Flight Mode` (`0x0F66`) confirms with `Success`, then disables BLE advertising, pairing, and active connections while therapy and local alarms continue. Flight mode persists across reboot and can only be exited on the pump (`Settings -> Flight Mode`).
  - **Not supported:** extended and multiwave bolus, relative temp basal, bolus and temp basal templates.
- **IDD Record Access Control Point** and **IDD History Data:** the phone reads the stored history (at most 2,304 pump events).
  - **Requests:** Report Records and Report Number of Records, for all records or for sequence numbers greater than or equal to a value; Abort. Records cannot be deleted. Other operators answer `Operator not supported`, a filter on time `Operand not supported`.
  - **Sync:** ask for the last known sequence number + 1. `No records found` means that nothing is new. The Status Changed flag `History Event Recorded` says when to look; it can also be set by an event that is not exported.
  - **Sequence numbers** increment by 1 for each exported record and never change. Internal audit entries that are not exported consume no sequence numbers.
  - **Time:** each event group follows one Reference Time record, so its Relative Offset is 0. Multi-block basal profile updates share one Reference Time record ahead of block 1 so the `0x00F0` block records stay adjacent. Times are UTC: time zone 0 and DST offset 0. After a clock change, the order of the records is right, not the times.
  - **Events:** bolus programmed and delivered (both parts), temp basal started, changed and ended (including `Error abort` after a restart), profile template activated (`0x00CC`), basal rate profile template time block changed (`0x00F0`), basal rate changed, total daily insulin (with the `Date Time Changed Warning` flag set when the clock shifted during that day), therapy control state changed, alarms and faults (`Annunciation Status Changed`), priming (`Priming Done`), and reference time when the clock is set. A bolus that was interrupted by a power cut is delivered with `Error abort`. Retract and missed basal doses are not exported.
  - **During an export** the other requests are refused with `Procedure Already in Progress`, except Abort and Set Therapy Control State with `Stop`. `Stop` works at once: the export ends with `Procedure not completed`, followed by the response to `Stop`.
  - A part that cannot be read or sent ends the export with `Procedure not completed`, never with `Success`.
- The phone reads the status after it reconnects. Changes it missed are not indicated again.

---

## 3. Device Information Service (DIS)

Implements [Device Information Service 1.1](https://www.bluetooth.com/specifications/specs/device-information-service-1-1/) with:
- Manufacturer Name String
- Model Number String
- Firmware / Software Revision String
- Serial Number String (`IB-` and the chip ID)
- System ID (from the chip ID, with a locally administered OUI)

Readable without pairing, which is only possible while the pairing window is open.

Verification: DIS conformance cases in [`test_dis.py`](../tests/ble_conformance/test_dis.py).

---

## 4. Current Time Service (CTS)

Implements [Current Time Service 1.1](https://www.bluetooth.com/specifications/specs/current-time-service-1-1/) for pump RTC synchronization and basal schedule alignment.

- Reading and writing both require the authenticated bond.
- Internal time is UTC. Current Time exposes local time when a time zone is set (and UTC before a time zone is set). Writes convert local time back to UTC when a time zone is set. Dates outside 2025–2099, impossible dates, nonexistent DST-gap times, and impossible times are refused with `Data field ignored` (`0x80`).
- Current Time notifications are sent with the matching adjust-reason bits when the clock, time zone, or DST offset changes.
- Local Time Information (time zone and DST offset) can be read and written. Local time only decides when the basal schedule and the daily total start a new day, and what the screen and CTS Current Time show.
- The user chooses a time zone on the pump once; delivery is blocked until then. The pump then changes to and from summer time by itself, using rules generated from the IANA time zone database (`scripts/generate_time_zones.py`).
- When the phone writes another time zone, the pump asks the user to confirm it, or uses it at once if the user chose "Automatic". When only the DST offset differs, the pump follows the phone.
- A changed time zone or DST offset is not a clock change and does not block delivery.

Verification: CTS conformance cases in [`test_cts.py`](../tests/ble_conformance/test_cts.py).

---

## 5. Battery Service (BAS)

Implements the standard [Bluetooth Battery Service](https://www.bluetooth.com/specifications/specs/battery-service/) reporting battery state-of-charge percentage derived from `PowerService`.

- Reading and notifications require the authenticated bond, as the Insulin Delivery Profile (6.1) recommends.
- Changes are notified, also after a reconnect. Reading fails while the battery is not measured.

Verification: BAS conformance cases in [`test_bas.py`](../tests/ble_conformance/test_bas.py).

---

## 6. Bond Management Service (BMS)

Optionally implements [Bond Management Service 1.0.1](https://www.bluetooth.com/specifications/specs/bond-management-service-1-0-1/) for devices supporting multiple bonded peers.

---

## 7. Insulin Delivery Automation Service (IDAS)

Custom service for monitoring and controlling the standalone AID loop (`AidService`, Phase 4).

- **Base 128-bit UUID Namespace:** `TBD` *(dedicated random 128-bit InsuBox UUID base to be assigned before Phase 3 freeze)*
  - Service UUID: `TBD-IDAS-SVC`
  - IDD Automation Status: `TBD-IDAS-STATUS`
  - IDD Automation Control Point: `TBD-IDAS-CP`
  - IDD Automation Command Data: `TBD-IDAS-DATA`

| Characteristic Name | Requirement | Properties | Security |
|---|---|---|---|
| IDD Automation Status | Mandatory | Read, Notify (CCCD) | Authenticated + Encrypted + Authorization Required |
| IDD Automation Control Point | Mandatory | Write, Indicate (CCCD) | Authenticated + Encrypted + Authorization Required |
| IDD Automation Command Data | Mandatory | Notify (CCCD) | Authenticated + Encrypted + Authorization Required |

### 7.1 IDD Automation Status

| Field Name | Requirement | Data Type | Size (octets) | Unit | Byte Order |
|---|---|---|---|---|---|
| AID State | Mandatory | ENUM | 1 | None | N/A |
| AID Suspend Remaining Time | Mandatory | UINT16 | 2 | minutes | LSO…MSO |
| Last Insulin Recommendation | Mandatory | SFLOAT | 2 | IU | LSO…MSO |
| Flags | Mandatory | BITFIELD (UINT8) | 1 | None | N/A |

#### AID State Enum (Hamming-coded)

| Description | Value | Meaning |
|---|---|---|
| Undetermined | `0x0F` | AID state is undetermined |
| Stopped | `0x33` | AID loop is stopped (open-loop / manual mode) |
| Running | `0x55` | AID loop is actively running |
| Suspended | `0x77` | AID loop is temporarily suspended (`AID Suspend Remaining Time` active; scheduled basal may still run) |
| Error | `0x99` | AID loop is in an error state |
| RFU | All other values | Reserved for future use |

#### Flags Bitfield (`UINT8`)

| Bit | Mask | Meaning |
|---|---|---|
| 0 | `0x01` | `Last Insulin Recommendation` field is valid |
| 1 | `0x02` | CGM data is fresh (within configured staleness window) |
| 2 | `0x04` | Recommendation was clamped by `SafetySupervisor` |
| 3–7 | `0xF8` | Reserved for future use (must be `0`) |

### 7.2 IDD Automation Control Point

Multi-record responses are sent via **IDD Automation Command Data** notifications followed by an indication on **IDD Automation Control Point** confirming completion.

| Op Code | Procedure | Requirement | Request Operand |
|---|---|---|---|
| `0x01` | Set AID State | Mandatory | `AID State` (1 B) + optional `AID Suspend Remaining Time` (2 B, required iff `Suspended`) |
| `0x02` | Get AID State | Mandatory | None |
| `0x03` | Set Algorithm Mode | Mandatory | `Algorithm Mode` (1 B) |
| `0x04` | Get Algorithm Mode | Mandatory | None |

#### Algorithm Mode Enum (Hamming-coded)

| Description | Value | Meaning |
|---|---|---|
| Open Loop (Disabled) | `0x0F` | Automated adjustments disabled |
| Temp Basal Only | `0x33` | Automated temporary basal rates only |
| Temp Basal + Micro-Bolus (SMB) | `0x55` | Automated temp basals and bounded micro-boluses |
| RFU | All other values | Reserved for future use |

### 7.3 IDD Automation Command Data

| Field Name | Requirement | Data Type | Size (octets) | Byte Order |
|---|---|---|---|---|
| Response Op Code | Mandatory | ENUM | 1 | N/A |
| Operand | Mandatory | Variable | Variable | LSO…MSO |

- **Get AID State response (`0x02`):** `AID State` (1 B) + `AID Suspend Remaining Time` (2 B).
- **Get Algorithm Mode response (`0x04`):** `Algorithm Mode` (1 B).

---

## 8. InsuBox Settings Service (ISS)

Custom service for InsuBox-specific configuration (such as direct **Dexcom G7** pairing credentials).

- Service UUID: `TBD-ISS-SVC` *(provisional — freeze before Phase 3)*
- InsuBox Settings Control Point: `TBD-ISS-CP` (Write, Indicate, Authenticated + Encrypted + Authorization Required)
- InsuBox Settings Data: `TBD-ISS-DATA` (Notify, Authenticated + Encrypted + Authorization Required)

### 8.1 InsuBox Settings Control Point Procedures

| Op Code | Procedure | Requirement | Request Operand |
|---|---|---|---|
| `0x50` | Set Dexcom G7 Pairing Info | Optional | `G7 Pairing Payload` (see below) |
| `0x51` | Get Dexcom G7 Pairing Info | Optional | None |

#### Dexcom G7 Pairing Payload *(Pending Phase 4 G7 Protocol Verification)*

> **Note:** InsuBox targets **Dexcom G7 only** (legacy 6/8-char Dexcom G6 transmitter IDs are not supported). Before freezing this payload in Phase 3/4, verify the exact G7 BLE advertising/matching derivation (4-digit pairing code + optional serial / 16-bit CRC).

| Field Name | Requirement | Data Type | Size (octets) | Notes |
|---|---|---|---|---|
| Pairing Code | Mandatory | ASCII Digits | 4 | 4-digit Dexcom G7 applicator pairing code (`"0000"`–`"9999"`) |
| Flags | Mandatory | UINT8 | 1 | Bit 0: optional serial/CRC filter present |
| Serial / CRC Filter | Optional | UINT16 / CHAR[] | Variable | Exact format TBD after G7 BLE protocol verification |

### 8.2 InsuBox Settings Data

| Field Name | Requirement | Data Type | Size (octets) | Byte Order |
|---|---|---|---|---|
| Response Op Code | Mandatory | ENUM | 1 | N/A |
| Operand | Mandatory | Variable | Variable | LSO…MSO |

- **Get Dexcom G7 Pairing Info response (`0x51`):** Returns the currently stored `G7 Pairing Payload` (or empty/unset status flag if unconfigured).
