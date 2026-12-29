/*
 @licstart  The following is the entire license notice for the JavaScript code in this file.

 The MIT License (MIT)

 Copyright (C) 1997-2020 by Dimitri van Heesch

 Permission is hereby granted, free of charge, to any person obtaining a copy of this software
 and associated documentation files (the "Software"), to deal in the Software without restriction,
 including without limitation the rights to use, copy, modify, merge, publish, distribute,
 sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in all copies or
 substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
 BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
 DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

 @licend  The above is the entire license notice for the JavaScript code in this file
*/
var NAVTREE =
[
  [ "InsuBox", "index.html", [
    [ "InsuBox Firmware", "index.html", "index" ],
    [ "Contributing to InsuBox", "md_CONTRIBUTING.html", [
      [ "1. How to Contribute", "md_CONTRIBUTING.html#autotoc_md1-how-to-contribute", null ],
      [ "2. AI-Assisted Contributions Policy", "md_CONTRIBUTING.html#autotoc_md2-ai-assisted-contributions-policy", null ],
      [ "3. Safety-Critical Coding Standards", "md_CONTRIBUTING.html#autotoc_md3-safety-critical-coding-standards", [
        [ "Code Style &amp; Formatting", "md_CONTRIBUTING.html#code-style--formatting", null ]
      ] ],
      [ "4. Pull Request Checklist", "md_CONTRIBUTING.html#autotoc_md4-pull-request-checklist", null ],
      [ "5. Licensing &amp; Compliance", "md_CONTRIBUTING.html#autotoc_md5-licensing--compliance", null ]
    ] ],
    [ "InsuBox Firmware Architecture", "md_doc_2architecture.html", [
      [ "1. Core Architectural Principles", "md_doc_2architecture.html#autotoc_md1-core-architectural-principles", null ],
      [ "2. System Component Diagram", "md_doc_2architecture.html#autotoc_md2-system-component-diagram", null ],
      [ "3. Subsystem Overview &amp; Status", "md_doc_2architecture.html#autotoc_md3-subsystem-overview--status", [
        [ "<span class=\"tt\">PumpService</span> &amp; <span class=\"tt\">IPumpDevice</span> (Class C)", "md_doc_2architecture.html#pumpservice--ipumpdevice-class-c", null ],
        [ "<span class=\"tt\">PowerService</span> &amp; <span class=\"tt\">IPowerDevice</span> (Class B — Implemented)", "md_doc_2architecture.html#powerservice--ipowerdevice-class-b--implemented", null ],
        [ "<span class=\"tt\">DfuService</span> &amp; MCUboot USB-C Updates (Class B — Implemented, HW HIL Pending <span class=\"tt\">v0.3</span>)", "md_doc_2architecture.html#dfuservice--mcuboot-usb-c-updates-class-b--implemented-hw-hil-pending-v03", null ],
        [ "<span class=\"tt\">HmiService</span> &amp; <span class=\"tt\">IHmiDevice</span> (Class B — Implemented)", "md_doc_2architecture.html#hmiservice--ihmidevice-class-b--implemented", null ],
        [ "<span class=\"tt\">ControlService</span> &amp; <span class=\"tt\">BLEComm</span> (Class B/C — Implemented; IDAS and Settings Planned, Phase 3)", "md_doc_2architecture.html#controlservice--blecomm-class-bc--implemented-idas-and-settings-planned-phase-3", null ],
        [ "<span class=\"tt\">CgmService</span> &amp; <span class=\"tt\">AidService</span> (Class B — Planned, Phase 4)", "md_doc_2architecture.html#cgmservice--aidservice-class-b--planned-phase-4", null ],
        [ "<span class=\"tt\">ShellService</span> (Class A — Implemented, Dev/Bench Only)", "md_doc_2architecture.html#shellservice-class-a--implemented-devbench-only", null ]
      ] ],
      [ "4. Build &amp; Configuration Layers", "md_doc_2architecture.html#autotoc_md4-build--configuration-layers", null ]
    ] ],
    [ "InsuBox Bluetooth Interface Specification", "md_doc_2ble__interface__spec.html", [
      [ "1. Overview &amp; Design Principles", "md_doc_2ble__interface__spec.html#autotoc_md1-overview--design-principles", [
        [ "Phone Access", "md_doc_2ble__interface__spec.html#phone-access", null ],
        [ "Bluetooth Device Profile", "md_doc_2ble__interface__spec.html#bluetooth-device-profile", null ]
      ] ],
      [ "2. Insulin Delivery Service (IDS)", "md_doc_2ble__interface__spec.html#autotoc_md2-insulin-delivery-service-ids", [
        [ "Status (available now)", "md_doc_2ble__interface__spec.html#status-available-now", null ]
      ] ],
      [ "3. Device Information Service (DIS)", "md_doc_2ble__interface__spec.html#autotoc_md3-device-information-service-dis", null ],
      [ "4. Current Time Service (CTS)", "md_doc_2ble__interface__spec.html#autotoc_md4-current-time-service-cts", null ],
      [ "5. Battery Service (BAS)", "md_doc_2ble__interface__spec.html#autotoc_md5-battery-service-bas", null ],
      [ "6. Bond Management Service (BMS)", "md_doc_2ble__interface__spec.html#autotoc_md6-bond-management-service-bms", null ],
      [ "7. Insulin Delivery Automation Service (IDAS)", "md_doc_2ble__interface__spec.html#autotoc_md7-insulin-delivery-automation-service-idas", [
        [ "7.1 IDD Automation Status", "md_doc_2ble__interface__spec.html#autotoc_md71-idd-automation-status", [
          [ "AID State Enum (Hamming-coded)", "md_doc_2ble__interface__spec.html#aid-state-enum-hamming-coded", null ],
          [ "Flags Bitfield (<span class=\"tt\">UINT8</span>)", "md_doc_2ble__interface__spec.html#flags-bitfield-uint8", null ]
        ] ],
        [ "7.2 IDD Automation Control Point", "md_doc_2ble__interface__spec.html#autotoc_md72-idd-automation-control-point", [
          [ "Algorithm Mode Enum (Hamming-coded)", "md_doc_2ble__interface__spec.html#algorithm-mode-enum-hamming-coded", null ]
        ] ],
        [ "7.3 IDD Automation Command Data", "md_doc_2ble__interface__spec.html#autotoc_md73-idd-automation-command-data", null ]
      ] ],
      [ "8. InsuBox Settings Service (ISS)", "md_doc_2ble__interface__spec.html#autotoc_md8-insubox-settings-service-iss", [
        [ "8.1 InsuBox Settings Control Point Procedures", "md_doc_2ble__interface__spec.html#autotoc_md81-insubox-settings-control-point-procedures", [
          [ "Dexcom G7 Pairing Payload <em>(Pending Phase 4 G7 Protocol Verification)</em>", "md_doc_2ble__interface__spec.html#dexcom-g7-pairing-payload-pending-phase-4-g7-protocol-verification", null ]
        ] ],
        [ "8.2 InsuBox Settings Data", "md_doc_2ble__interface__spec.html#autotoc_md82-insubox-settings-data", null ]
      ] ]
    ] ],
    [ "InsuBox Firmware Roadmap", "md_doc_2roadmap.html", [
      [ "Phase 0 — Governance, Docs Cleanup &amp; CI Foundation", "md_doc_2roadmap.html#phase-0--governance-docs-cleanup--ci-foundation", null ],
      [ "Phase 1 — Existing Code Cleanup, Hardware-Driver Polish &amp; Unit Test Baseline", "md_doc_2roadmap.html#phase-1--existing-code-cleanup-hardware-driver-polish--unit-test-baseline", null ],
      [ "Phase 2 — Safety Core, <span class=\"tt\">v0.3</span> Bring-Up &amp; IEC 60601-2-24 Verification", "md_doc_2roadmap.html#phase-2--safety-core-v03-bring-up--iec-60601-2-24-verification", null ],
      [ "Phase 3 — BLE Companion Interface, HMI Safety UX &amp; DFU", "md_doc_2roadmap.html#phase-3--ble-companion-interface-hmi-safety-ux--dfu", null ],
      [ "Phase 4 — Standalone AID Loop (Dexcom G7 + <span class=\"tt\">AidService</span>)", "md_doc_2roadmap.html#phase-4--standalone-aid-loop-dexcom-g7--aidservice", null ]
    ] ],
    [ "InsuBox Software Test Plan", "md_doc_2test__plan.html", [
      [ "1. Software Safety Classification &amp; Coverage Targets", "md_doc_2test__plan.html#autotoc_md1-software-safety-classification--coverage-targets", null ],
      [ "2. Automated Verification Gates (CI &amp; Local)", "md_doc_2test__plan.html#autotoc_md2-automated-verification-gates-ci--local", [
        [ "2.1 Code Formatting (<span class=\"tt\">clang-format</span>)", "md_doc_2test__plan.html#autotoc_md21-code-formatting-clang-format", null ],
        [ "2.2 Unit Tests (<span class=\"tt\">./run_tests.sh</span> / <span class=\"tt\">west twister</span>)", "md_doc_2test__plan.html#autotoc_md22-unit-tests-run_testssh--west-twister", null ],
        [ "2.3 Code Coverage (<span class=\"tt\">gcovr</span> — Matches CI)", "md_doc_2test__plan.html#autotoc_md23-code-coverage-gcovr--matches-ci", null ],
        [ "2.4 BLE End-to-End Tests", "md_doc_2test__plan.html#autotoc_md24-ble-end-to-end-tests", null ],
        [ "2.5 Build &amp; Clinical Config Segregation Checks", "md_doc_2test__plan.html#autotoc_md25-build--clinical-config-segregation-checks", null ]
      ] ],
      [ "3. Writing New Unit Tests", "md_doc_2test__plan.html#autotoc_md3-writing-new-unit-tests", null ]
    ] ],
    [ "USB-C Firmware Updates &amp; MCUboot (<span class=\"tt\">insubox_v0_3</span>)", "md_doc_2usb__dfu.html", [
      [ "1. Two-Tier Signing Key Model", "md_doc_2usb__dfu.html#autotoc_md1-two-tier-signing-key-model", [
        [ "Generating Your Own Signing Key (Required for Controlled / Personal Units)", "md_doc_2usb__dfu.html#generating-your-own-signing-key-required-for-controlled--personal-units", null ]
      ] ],
      [ "2. Building with <span class=\"tt\">sysbuild</span>", "md_doc_2usb__dfu.html#autotoc_md2-building-with-sysbuild", [
        [ "Clinical Build (Default — USB MCUmgr Disabled Until HMI Confirmation)", "md_doc_2usb__dfu.html#clinical-build-default--usb-mcumgr-disabled-until-hmi-confirmation", null ],
        [ "Bench Auto-DFU Build (Debug Only — Blocked in Clinical CI)", "md_doc_2usb__dfu.html#bench-auto-dfu-build-debug-only--blocked-in-clinical-ci", null ]
      ] ],
      [ "3. Initial Flash (SWD — Controlled Units or Blank Boards)", "md_doc_2usb__dfu.html#autotoc_md3-initial-flash-swd--controlled-units-or-blank-boards", null ],
      [ "4. Normal USB-C Update (In-App Dual-Slot MCUmgr)", "md_doc_2usb__dfu.html#autotoc_md4-normal-usb-c-update-in-app-dual-slot-mcumgr", null ],
      [ "5. Unbrick / Devkit First-Flash Recovery (MCUboot USB DFU)", "md_doc_2usb__dfu.html#autotoc_md5-unbrick--devkit-first-flash-recovery-mcuboot-usb-dfu", null ]
    ] ],
    [ "Namespaces", "namespaces.html", [
      [ "Namespace List", "namespaces.html", "namespaces_dup" ],
      [ "Namespace Members", "namespacemembers.html", [
        [ "All", "namespacemembers.html", "namespacemembers_dup" ],
        [ "Functions", "namespacemembers_func.html", null ],
        [ "Variables", "namespacemembers_vars.html", null ],
        [ "Typedefs", "namespacemembers_type.html", null ],
        [ "Enumerations", "namespacemembers_enum.html", null ]
      ] ]
    ] ],
    [ "Classes", "annotated.html", [
      [ "Class List", "annotated.html", "annotated_dup" ],
      [ "Class Index", "classes.html", null ],
      [ "Class Hierarchy", "hierarchy.html", "hierarchy" ],
      [ "Class Members", "functions.html", [
        [ "All", "functions.html", "functions_dup" ],
        [ "Functions", "functions_func.html", "functions_func" ],
        [ "Variables", "functions_vars.html", "functions_vars" ],
        [ "Typedefs", "functions_type.html", null ],
        [ "Enumerations", "functions_enum.html", null ]
      ] ]
    ] ],
    [ "Files", "files.html", [
      [ "File List", "files.html", "files_dup" ],
      [ "File Members", "globals.html", [
        [ "All", "globals.html", "globals_dup" ],
        [ "Functions", "globals_func.html", "globals_func" ],
        [ "Variables", "globals_vars.html", null ],
        [ "Typedefs", "globals_type.html", null ],
        [ "Enumerations", "globals_enum.html", null ],
        [ "Enumerator", "globals_eval.html", null ],
        [ "Macros", "globals_defs.html", null ]
      ] ]
    ] ]
  ] ]
];

var NAVTREEINDEX =
[
"ActiveAnnunciations_8h.html",
"IdsEnums_8h.html#a450fa252027a1c5239a242d66770f581a88559a0cfd8250c9d65970cc145c92d4",
"SafetyLimitsScreen_8h_source.html",
"bt__ids_8cpp.html#a9a7c4ac13d1ed02b8e4851218f337520",
"classDeliveryLedger.html#ae363e9ba8ee6ce5531548fd4b88f24ed",
"classHmiServiceTest.html#ad7aa26dc3f27cd57e84fc91d8d676706",
"classMainScreenVfbTest.html#a95d301c872b9608e20b302c87155c605",
"classPumpService.html#acaea8e6ebd1af17cc38d1586da1246db",
"classhmi__test_1_1VfbEncoderHarness.html#ac7cd2ac298e91894a7b3c548a4ca8ebf",
"classhmi__ui_1_1MainScreen.html#a000e786186379ea7f50088c447533a02",
"classhmi__ui_1_1SettingsScreen.html#a9266c6989bcede0eae7925b7d894b983",
"classhmi__ui_1_1TimeScreen.html#aad1c1a78e35fc981f8d7c1c149393191",
"classutils_1_1mutex.html#aaf1bb0807593cc148d13d3f7e2ef9525",
"md_CONTRIBUTING.html#autotoc_md5-licensing--compliance",
"namespacemembers_b.html",
"power_2mocks_2MockGpio_8cpp.html#abb1f5cb165f4032cbe0519dca12e4cf2",
"structDrv8428Config.html#ad3f71b80dbe2eadd48d6dd0e12336037",
"structPumpService_1_1CommandWorkContainer.html#ad6e8fb6341a1c96687c1b0205fb6aaff",
"structhmi__ui_1_1HoldConfirmConfig.html#a5e4eead671bf60c2dc540200f0f5656a",
"tst__CurrentTimeWriter_8cpp.html#ae8a99d02857d95bf13cfbbacbbd4b6c0",
"tst__InsulinDeliveryDevice_8cpp.html#a0c2ee361ff6531e005d81732faae91e8",
"tst__SafetySupervisor_8cpp.html#a82060a80185c7eef97fb316650986a41"
];

var SYNCONMSG = 'click to disable panel synchronization';
var SYNCOFFMSG = 'click to enable panel synchronization';
var LISTOFALLMEMBERS = 'List of all members';