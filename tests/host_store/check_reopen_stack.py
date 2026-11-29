#!/usr/bin/env python3
"""Conservatively sum named Store startup frames, leaving other calls to the reserve."""

import argparse
from dataclasses import dataclass, field
from functools import cache
import os
from pathlib import Path
import re
import shutil
import subprocess


RESERVE = 1024  # Deeper calls, interrupts, and compiler variation.
PATHS = {
    "primary_history": ("decode_record", "valid_record", "app_make_snapshot", "advance"),
    "primary_history_validation": ("decode_record", "valid_record", "app_make_snapshot", "state_valid"),
    "primary_epoch_commit": ("write_record", "encode_record", "valid_record", "app_make_snapshot", "advance"),
}
OFFLINE_PATHS = {
    "sidecar_decode": ("read_offline", "decode_offline", "offline_valid"),
    "sidecar_initialization": ("write_offline", "offline_valid"),
}
OPENERS = {"store_open", "store_open_with_offline"}
ROLES = {"app_main", "open_store", *OPENERS}
ROLES.update(role for path in (*PATHS.values(), *OFFLINE_PATHS.values()) for role in path)
SYMBOL = re.compile(r"^([0-9a-f]+) <(.+)>:$")
ROLE = re.compile(r"(?:\(anonymous namespace\)::)?(" + "|".join(sorted(ROLES)) +
                  r")(?:\([^()]*\))?(?: \[clone [^\]]+\])?")
INSTRUCTION = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)(?:\s+(.*))?$")
TARGET = re.compile(r"(?:^|[,#]\s*)([0-9a-f]+)\s+<.+>$")
BRANCHES = {"beq", "bne", "blt", "bge", "bltu", "bgeu", "ble", "bgt", "bleu", "bgtu",
            "beqz", "bnez", "blez", "bgez", "bltz", "bgtz"}
SP = {"sp", "x2"}


@dataclass
class Function:
    role: str
    instructions: dict[int, tuple[str, str]] = field(default_factory=dict)


def read_functions(objdump: Path, elf: Path) -> dict[int, Function]:
    functions = {}
    current = None
    argv = [str(objdump), "-d", "-C", "--no-show-raw-insn", "--", str(elf)]
    with subprocess.Popen(argv,  # nosec B603 - Caller-selected tool, fixed options and checked ELF.
                          stdout=subprocess.PIPE, text=True) as proc:
        for line in proc.stdout:
            if symbol := SYMBOL.fullmatch(line.rstrip()):
                current = None
                if role := ROLE.fullmatch(symbol[2]):
                    if role[1] == "app_main" and symbol[2] != "app_main":
                        continue
                    address = int(symbol[1], 16)
                    if address in functions:
                        raise ValueError(f"ambiguous symbol at {address:#x}")
                    current = functions[address] = Function(role[1])
            elif current is not None and (op := INSTRUCTION.fullmatch(line.rstrip())):
                address = int(op[1], 16)
                if address in current.instructions:
                    raise ValueError(f"ambiguous instruction at {address:#x}")
                current.instructions[address] = (op[2], op[3] or "")
        if proc.wait():
            raise ValueError(f"objdump failed with exit {proc.returncode}")
    return functions


def frame(entry: int, function: Function) -> tuple[int, set[int]]:
    """Follow only local frame edges. Calls use the RISC-V callee-preserved SP."""
    code = function.instructions
    addresses = list(code)
    following = dict(zip(addresses, addresses[1:]))
    if not addresses or addresses[0] != entry:
        raise ValueError(f"missing instructions for {function.role} at {entry:#x}")
    active = {}
    calls = set()
    maximum = 0
    pending = [(entry, 0, None)]
    while pending:
        address, depth, previous = pending.pop()
        if address not in code:
            raise ValueError(f"unresolved branch in {function.role} to {address:#x}")
        op, args = code[address]
        target = TARGET.search(args)
        destination = int(target[1], 16) if target else None
        operands = args.split("#", 1)[0].split(" <", 1)[0].strip().split(",")
        writes_sp = operands[0] in SP and op not in BRANCHES
        adjustment = 0
        if writes_sp:
            if op == "addi" and len(operands) == 3 and operands[1] in SP:
                adjustment = int(operands[2], 0)
                if not -2048 <= adjustment <= 2047:
                    raise ValueError(f"invalid stack immediate in {function.role} at {address:#x}")
            elif (op == "add" and len(operands) == 3 and operands[1] in SP
                  and previous is not None and following.get(previous) == address
                  and code[previous][0] == "lui"):
                register = operands[2]
                if not (literal := re.fullmatch(re.escape(register) + r",0x([0-9a-f]+)", code[previous][1])):
                    raise ValueError(f"unknown stack adjustment in {function.role} at {address:#x}")
                upper = int(literal[1], 16)
                if upper >= 1 << 20:
                    raise ValueError(f"invalid stack immediate in {function.role} at {address:#x}")
                word = upper << 12
                adjustment = word - (1 << 32) if word & (1 << 31) else word
            else:
                raise ValueError(f"unknown stack adjustment in {function.role} at {address:#x}: {op} {args}")
        if address in active:
            if active[address] != depth:
                raise ValueError(f"inconsistent stack depth in {function.role} at {address:#x}")
            continue
        active[address] = depth
        depth -= adjustment
        if depth < 0:
            raise ValueError(f"stack restored above entry in {function.role} at {address:#x}")
        maximum = max(maximum, depth)
        if op.startswith((".", "c.", "cm.")) or op in {"call", "tail", "unimp", "ebreak"}:
            raise ValueError(f"unsupported instruction in {function.role} at {address:#x}: {op}")
        if op in {"ret", "j", "jr"}:
            if destination in code and op != "ret":
                pending.append((destination, depth, address))
                continue
            if op != "ret" and destination is None:
                raise ValueError(f"unresolved tail in {function.role} at {address:#x}")
            if depth:
                raise ValueError(f"live stack at return or tail in {function.role} at {address:#x}")
            if destination is not None:
                calls.add(destination)
            continue
        if op in BRANCHES:
            if destination not in code:
                raise ValueError(f"unresolved branch in {function.role} at {address:#x}")
            pending.append((destination, depth, address))
        if op in {"jal", "jalr"}:
            if ((op == "jal" and destination is None) or destination in code
                    or (len(operands) > 1 and operands[0] != "ra")):
                raise ValueError(f"unsupported link transfer in {function.role} at {address:#x}")
            if destination is not None:
                calls.add(destination)
        elif op.startswith("j") or op.endswith("ret"):
            raise ValueError(f"unsupported jump in {function.role} at {address:#x}: {op}")
        if address not in following:
            raise ValueError(f"unexpected fallthrough in {function.role} at {address:#x}")
        pending.append((following[address], depth, address))
    return maximum, calls


def startup_usage(functions: dict[int, Function]) -> tuple[dict[str, int], dict[str, tuple[str, int]]]:
    @cache
    def measured(addr):
        return frame(addr, functions[addr])

    def callee(caller, roles):
        matches = [addr for addr in measured(caller)[1] if addr in functions and functions[addr].role in roles]
        if len(matches) != 1:
            raise ValueError(f"missing or ambiguous call from {functions[caller].role} at {caller:#x} to {sorted(roles)}")
        return matches[0]

    roots = [addr for addr, function in functions.items() if function.role == "app_main"]
    if len(roots) != 1:
        raise ValueError("missing or ambiguous app_main symbol")
    entry = roots[0]
    opener = callee(entry, OPENERS)
    prefix = [entry, opener]
    paths = PATHS
    if functions[opener].role == "store_open_with_offline":
        prefix.append(callee(opener, {"open_store"}))
        paths = PATHS | OFFLINE_PATHS
    totals = {}
    frames = {}
    for name, roles in paths.items():
        path = prefix.copy()
        for role in roles:
            path.append(callee(path[-1], {role}))
        totals[name] = sum(measured(addr)[0] for addr in path)
        frames.update({f"{addr:#x}": (functions[addr].role, measured(addr)[0]) for addr in path})
    return totals, frames


def main() -> None:
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument("elf", type=Path)
    args.add_argument("sdkconfig", type=Path)
    args.add_argument("objdump")
    a = args.parse_args()
    config = a.sdkconfig.read_text()
    budgets = re.findall(r"^CONFIG_ESP_MAIN_TASK_STACK_SIZE=([0-9]+)$", config, re.M)
    targets = re.findall(r'^CONFIG_IDF_TARGET="(esp32c[36])"$', config, re.M)
    if len(budgets) != 1 or len(targets) != 1:
        raise SystemExit("missing or ambiguous C3/C6 main-task stack configuration")
    budget = int(budgets[0])
    try:
        selected = a.objdump if "/" in a.objdump else shutil.which(a.objdump)
        if selected is None:
            raise ValueError(f"objdump not found: {a.objdump}")
        objdump = Path(selected).resolve(strict=True)
        if not objdump.is_file() or not os.access(objdump, os.X_OK):
            raise ValueError(f"objdump is not a regular executable: {objdump}")
        elf = a.elf.resolve(strict=True)
        if not elf.is_file():
            raise ValueError(f"ELF is not a regular file: {elf}")
        paths, frames = startup_usage(read_functions(objdump, elf))
    except (OSError, RuntimeError, ValueError) as error:
        raise SystemExit(str(error)) from error
    maximum = max(paths.values())
    margin = budget - RESERVE - maximum
    print(f"{targets[0]} history-reopen named stack subtotal={maximum} B, main={budget} B, "
          f"reserve={RESERVE} B, margin={margin} B, paths={paths}, frames={frames}")
    if maximum > budget - RESERVE:
        raise SystemExit("history-reopen stack path exceeds safe main-task budget")


if __name__ == "__main__":
    main()
