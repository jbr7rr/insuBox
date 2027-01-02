#!/usr/bin/env python3
"""Check linked ARM stack budgets for pump startup on v0.3."""

import argparse
import re
import subprocess


WORK_QUEUE_BYTES = 4096
# Leave room for the indirect flash driver, listeners, and Zephyr thread/exception frames.
UNMODELED_BYTES = 1024
REGISTER_BYTES_PER_FRAME = 112
BOOT_HANDLER = "PumpService::initWork<&PumpService::initializeOnWorkQueue>"
COMMAND_HANDLER = "PumpService::initWork<&PumpService::processQueuedCommands>"
LEDGER_LOAD = "DeliveryLedger::loadAllState()"
THERAPY_COMMIT = "DeliveryLedger::commitTherapyConfig("
THERAPY_PERSIST = "DeliveryLedger::persistTherapyConfig("
ZMS_WRITE = "ZmsStorage::write("
ZMS_GC_PATH = ("zms_write", "zms_gc", "zms_add_empty_ate", "zms_flash_ate_wrt", "zms_flash_al_wrt")
SYMBOL = re.compile(r"^([0-9a-f]+) <(.+)>:$", re.MULTILINE)
STACK_SUBTRACT = re.compile(r"\bsub(?:\.?w)?\s+sp, (?:sp, )?#(\d+)")
DIRECT_CALL = re.compile(r"\b(?:blx?|b(?:\.w)?)\s+([0-9a-f]+)\s+<")


def check(disassembly):
    symbols = list(SYMBOL.finditer(disassembly))
    functions = {}
    for symbol, following in zip(symbols, [*symbols[1:], None]):
        code = disassembly[symbol.end() : following.start() if following else len(disassembly)]
        functions[symbol[2]] = (symbol[1].lstrip("0"), code)

    def find(prefix):
        names = [name for name in functions if name.startswith(prefix)]
        if len(names) != 1:
            raise ValueError(f"Expected one symbol for {prefix}, found {names}")
        return functions[names[0]]

    def chain_budget(path, indirect=()):
        frames = [find(prefix) for prefix in path]
        for i, (_, code) in enumerate(frames[:-1]):
            if i not in indirect and frames[i + 1][0] not in DIRECT_CALL.findall(code):
                raise ValueError(f"Expected linked call from {path[i]} to {path[i + 1]}")
        # Sum immediate stack allocations and bound all saved core and FP registers separately.
        return sum(
            sum(map(int, STACK_SUBTRACT.findall(code))) + REGISTER_BYTES_PER_FRAME for _, code in frames
        )

    def frame_bytes(name):
        _, code = find(name)
        return sum(map(int, STACK_SUBTRACT.findall(code))) + REGISTER_BYTES_PER_FRAME

    def worst_direct_path(start_prefix, target_prefix):
        start_name = next((name for name in functions if name.startswith(start_prefix)), None)
        target_name = next((name for name in functions if name.startswith(target_prefix)), None)
        if start_name is None or target_name is None:
            raise ValueError(f"Missing symbol for direct path {start_prefix} -> {target_prefix}")
        addr_to_name = {addr: name for name, (addr, _) in functions.items()}
        best = None

        def dfs(curr, path, seen):
            nonlocal best
            if curr == target_name:
                cost = sum(frame_bytes(n) for n in path)
                if best is None or cost > best[0]:
                    best = (cost, list(path))
                return
            _, code = functions[curr]
            for callee_addr in set(DIRECT_CALL.findall(code)):
                callee = addr_to_name.get(callee_addr)
                if callee and callee not in seen and len(path) < 8:
                    seen.add(callee)
                    path.append(callee)
                    dfs(callee, path, seen)
                    path.pop()
                    seen.remove(callee)

        dfs(start_name, [start_name], {start_name})
        if best is None:
            raise ValueError(f"No linked call path from {start_prefix} to {target_prefix}")
        return best[1]

    queue = "work_queue_main"
    startup = [queue, BOOT_HANDLER]
    worker = find(BOOT_HANDLER)[1]
    if find(LEDGER_LOAD)[0] not in DIRECT_CALL.findall(worker):
        startup.append("PumpService::initializeOnWorkQueue()")
    load_chain = [*startup, LEDGER_LOAD]
    if any(name.startswith("DeliveryLedger::loadTherapyConfig(") for name in functions):
        load_chain.append("DeliveryLedger::loadTherapyConfig(")
    load_bytes = chain_budget(load_chain, indirect=(0,))
    cmd_to_commit = worst_direct_path(COMMAND_HANDLER, THERAPY_COMMIT)
    persist_tail = []
    if any(name.startswith(THERAPY_PERSIST) for name in functions):
        if find(THERAPY_PERSIST)[0] in DIRECT_CALL.findall(find(THERAPY_COMMIT)[1]):
            persist_tail.append(THERAPY_PERSIST)
    gc_chain = [queue, *cmd_to_commit, *persist_tail, ZMS_WRITE, *ZMS_GC_PATH]
    # Indirect edges: Zephyr workqueue callback (0) and IStorage vtable into ZmsStorage::write.
    vtable_idx = len(gc_chain) - len(ZMS_GC_PATH) - 2
    gc_bytes = chain_budget(gc_chain, indirect=(0, vtable_idx))
    snapshot_bytes = chain_budget([*startup, "PumpService::publishTherapySnapshot()"], indirect=(0,))
    main = find("bg_thread_main")[1]
    for forbidden in (BOOT_HANDLER, LEDGER_LOAD):
        if find(forbidden)[0] in DIRECT_CALL.findall(main):
            raise ValueError(f"Main thread calls stack-heavy startup function {forbidden}")

    for name, size in (
        ("Boot ledger load", load_bytes),
        ("Therapy config commit through ZMS GC", gc_bytes),
        ("Initial snapshot publication", snapshot_bytes),
    ):
        print(f"{name}: {size} B modeled + {UNMODELED_BYTES} B reserved / {WORK_QUEUE_BYTES} B workqueue stack")
        if size + UNMODELED_BYTES > WORK_QUEUE_BYTES:
            raise ValueError(f"{name} exceeds the workqueue stack budget")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", help="Linked v0.3 zephyr.elf")
    parser.add_argument("--objdump", required=True, help="ARM objdump executable")
    args = parser.parse_args()
    try:
        check(subprocess.check_output([args.objdump, "-d", "-C", args.elf], text=True))
    except (ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"ERROR: {error}\n")


if __name__ == "__main__":
    main()
