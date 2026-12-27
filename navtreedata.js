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
        [ "<span class=\"tt\">PowerService</span> &amp; <span class=\"tt\">IPowerDevice</span> (Class B — Planned, Phase 2)", "md_doc_2architecture.html#powerservice--ipowerdevice-class-b--planned-phase-2", null ],
        [ "<span class=\"tt\">HmiService</span> &amp; <span class=\"tt\">IHmiDevice</span> (Class B — Implemented; Safety UX Planned, Phase 3)", "md_doc_2architecture.html#hmiservice--ihmidevice-class-b--implemented-safety-ux-planned-phase-3", null ],
        [ "<span class=\"tt\">ControlService</span> &amp; <span class=\"tt\">BLEComm</span> (Class B/C — Skeleton Implemented; Full IDS Planned, Phase 3)", "md_doc_2architecture.html#controlservice--blecomm-class-bc--skeleton-implemented-full-ids-planned-phase-3", null ],
        [ "<span class=\"tt\">CgmService</span> &amp; <span class=\"tt\">AidService</span> (Class B — Planned, Phase 4)", "md_doc_2architecture.html#cgmservice--aidservice-class-b--planned-phase-4", null ],
        [ "<span class=\"tt\">ShellService</span> (Class A — Implemented, Dev/Bench Only)", "md_doc_2architecture.html#shellservice-class-a--implemented-devbench-only", null ]
      ] ],
      [ "4. Build &amp; Configuration Layers", "md_doc_2architecture.html#autotoc_md4-build--configuration-layers", null ]
    ] ],
    [ "InsuBox Bluetooth Interface Specification", "md_doc_2ble__interface__spec.html", [
      [ "1. Overview &amp; Design Principles", "md_doc_2ble__interface__spec.html#autotoc_md1-overview--design-principles", [
        [ "Bluetooth Device Profile", "md_doc_2ble__interface__spec.html#bluetooth-device-profile", null ]
      ] ],
      [ "2. Insulin Delivery Service (IDS)", "md_doc_2ble__interface__spec.html#autotoc_md2-insulin-delivery-service-ids", null ],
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
        [ "2.2 Unit Tests (<span class=\"tt\">west twister</span>)", "md_doc_2test__plan.html#autotoc_md22-unit-tests-west-twister", null ],
        [ "2.3 Code Coverage (<span class=\"tt\">gcovr</span> — Matches CI)", "md_doc_2test__plan.html#autotoc_md23-code-coverage-gcovr--matches-ci", null ],
        [ "2.4 Build &amp; Clinical Config Segregation Checks", "md_doc_2test__plan.html#autotoc_md24-build--clinical-config-segregation-checks", null ]
      ] ],
      [ "3. Writing New Unit Tests", "md_doc_2test__plan.html#autotoc_md3-writing-new-unit-tests", null ]
    ] ],
    [ "Namespaces", "namespaces.html", [
      [ "Namespace List", "namespaces.html", "namespaces_dup" ],
      [ "Namespace Members", "namespacemembers.html", [
        [ "All", "namespacemembers.html", null ],
        [ "Functions", "namespacemembers_func.html", null ],
        [ "Variables", "namespacemembers_vars.html", null ],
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
"AlarmOverlay_8cpp.html",
"PowerServiceMessages_8h.html#ab3f0d1aaa7bb41b5927daaafbcab4cc2a1e23852820b9154316c7c06e2b7ba051",
"classControlService.html#a593e7ff80aa5327ebbeb25a39e1aad35",
"classIInsulinDeliveryDeviceCallback.html",
"classPumpService.html#a1fde612afce6d5b8c7d5293940640876",
"classhmi__ui_1_1BolusScreen.html#a531e629607d9296f9833b0b199dc2104",
"dir_a4935814f13a540f683bf390f3273be3.html",
"namespacehmi__ui.html#a60b53a248dbf0347249918f274a92ed4",
"structFakeStepperDriver_1_1State.html#a66b38c373186e18255fe86be150301a0",
"structhmi__ui_1_1HoldConfirmCallbacks.html",
"tst__ShellService_8cpp.html#aa59fe6cb2dc1072c7a4d6062a5263d20"
];

var SYNCONMSG = 'click to disable panel synchronization';
var SYNCOFFMSG = 'click to enable panel synchronization';
var LISTOFALLMEMBERS = 'List of all members';