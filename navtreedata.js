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
      [ "Verification", "md_doc_2ble__interface__spec.html#verification", null ],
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
        [ "2.4 BLE Test Suites", "md_doc_2test__plan.html#autotoc_md24-ble-test-suites", null ],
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
        [ "Functions", "namespacemembers_func.html", "namespacemembers_func" ],
        [ "Variables", "namespacemembers_vars.html", "namespacemembers_vars" ],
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
"IdsEnums_8h.html#a450fa252027a1c5239a242d66770f581",
"PumpServiceMessages_8h.html#ae31b3446d67c1a514fa79b83824e2aada6dc8992f35ea6d838796585218681f89",
"app_2src_2main_8cpp.html#a840291bc02cba5474a4cb46a9b9566fe",
"classDeliveryLedger.html#a99cdb091538908ebaee5162d8de2142a",
"classHmiService.html#a43b96a718bf9fe5e6880eef33a1f2a23",
"classInsuBoxPowerDevice.html#a76cbef307f9f9207acdcb3dfe4dd7c5a",
"classPumpService.html#a8472b8a7c8381e09c27da10313339d96",
"classTimeZoneManager.html#a85633822ab5781901503f6034327df32a8697250efc73639dd2a6e7da243ac68b",
"classble__common_1_1pump_1_1VirtualPump.html#ad0d7e8b7f94032b876ac78dcb2dee8a1",
"classhmi__ui_1_1HoldConfirmScreen.html#a3cbf50552b8a35abc69d1e291ede1c96",
"classhmi__ui_1_1SafetyLimitsScreen.html#a72db7c70e2b7a26c8f2145b1e64e0c6d",
"classhmi__ui_1_1TimeScreen.html#a019c99fea187f8f0e5e53fc07c3cf94f",
"dir_511c94d0dcfb88e7c4bf7a2fd8654f04.html",
"md_doc_2ble__interface__spec.html#status-available-now",
"namespaceconftest.html#a23b76e9713a93d6d152156503536229f",
"namespacetest__commands.html#ab2aa0ac7cfd6f0d2a00ed7b024bcf7c0",
"namespacetest__ids__command.html#ad6c3fd87b37d935ba2b72823700f4ac4",
"namespacetest__ids__status__reader.html#a4f1e529826cab519169c474b49e962dd",
"pump_2fakeInclude_2zephyr_2drivers_2gpio_8h.html#a5167a1984f366c2a4125ddbbc44d040b",
"structExpectedChange.html#ae57d1928fb8190fc4aded7e2040a7084",
"structPumpService_1_1PendingAnnunciationLog.html#a2d90c0e59e7a7d573fb6bc0ce03a3462",
"structhmi__ui_1_1HoldConfirmConfig.html#a5e4eead671bf60c2dc540200f0f5656a",
"tst__CurrentTimeCodec_8cpp.html#a4af33e2cf8773bfdae8688288a80def0",
"tst__InsuBoxDevice_8cpp.html#ac68394c878d44ce26cc23cfc3605a259",
"tst__PumpService_8cpp.html#aabfe550421cd8dd017f325f20168d91e"
];

var SYNCONMSG = 'click to disable panel synchronization';
var SYNCOFFMSG = 'click to enable panel synchronization';
var LISTOFALLMEMBERS = 'List of all members';