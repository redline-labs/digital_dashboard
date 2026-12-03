#!/usr/bin/env python3
"""Hold the simulator's boot to QEMU's, instruction by instruction.

Both start core 0 on the FSBL the boot header names, with the same flash
image, and trace pc, cpsr and r0-r14 before every instruction; the first line
where they differ is printed with the instructions that led to it. Workstation
only, not a test: QEMU is not a build dependency, and its models are not ours
(no BootROM register writes, no DCI calibration), so the useful range ends at
the first device read where the two legitimately disagree -- the trace up to
there is the comparison.

    sims/boards/bd992/tools/qemu_lockstep.py FIRMWARE.timg [--count 200000]
"""

from __future__ import annotations

import argparse
import re
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

WRAPPER = 276  # the .timg's own header before the flash image
QEMU_FLASH = 16 << 20  # QEMU's n25q128 must be exactly this size

REG = re.compile(r"R(\d\d)=([0-9a-f]{8})")
PSR = re.compile(r"PSR=([0-9a-f]{8})")


def word(b: bytes, at: int) -> int:
    return struct.unpack_from("<I", b, at)[0]


def qemu_trace(log: Path) -> list[tuple[int, ...]]:
    """(pc, cpsr, r0..r14) for each register dump in a -d cpu log."""
    out: list[tuple[int, ...]] = []
    regs: dict[int, int] = {}
    with log.open(errors="replace") as f:
        for line in f:
            for m in REG.finditer(line):
                regs[int(m.group(1))] = int(m.group(2), 16)
            m = PSR.search(line)
            if m and len(regs) == 16:
                out.append((regs[15], int(m.group(1), 16), *(regs[k] for k in range(15))))
                regs = {}
    return out


def sim_trace(path: Path) -> list[tuple[int, ...]]:
    with path.open() as f:
        return [tuple(int(x, 16) for x in line.split()) for line in f]


def show(label: str, t: tuple[int, ...]) -> str:
    regs = " ".join(f"r{k}={v:08x}" for k, v in enumerate(t[2:]))
    return f"  {label}: pc {t[0]:08x} cpsr {t[1]:08x} {regs}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("timg", type=Path)
    ap.add_argument("--count", type=int, default=200_000, help="instructions to compare")
    ap.add_argument("--sim", type=Path, default=Path("build/sims/boards/bd992/bd992_sim"))
    ap.add_argument("--qemu", default="qemu-system-arm")
    ap.add_argument("--timeout", type=float, default=120.0, help="seconds QEMU is given")
    ap.add_argument("--keep", type=Path, help="keep the work files in this directory")
    args = ap.parse_args()

    work = args.keep or Path(tempfile.mkdtemp(prefix="bd992_lockstep_"))
    work.mkdir(parents=True, exist_ok=True)
    flash = args.timg.read_bytes()[WRAPPER:]
    if len(flash) < 0x8C0 or word(flash, 0x20) != 0xAA995566:
        print("no Zynq boot header at the start of the flash image", file=sys.stderr)
        return 1
    source, length, start = word(flash, 0x30), word(flash, 0x34), word(flash, 0x3C)
    if start != 0:
        print(f"the FSBL starts at 0x{start:x}, not 0: this script loads it at 0", file=sys.stderr)
        return 1
    (work / "flash16.bin").write_bytes(flash[:QEMU_FLASH].ljust(QEMU_FLASH, b"\xff"))
    (work / "fsbl.bin").write_bytes(flash[source : source + length])

    subprocess.run(
        [str(args.sim), "run", str(args.timg), "--trace", str(work / "sim.trace"), "--trace-count", str(args.count)],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    log = work / "qemu.log"
    log.unlink(missing_ok=True)
    qemu = subprocess.Popen(
            [args.qemu, "-M", "xilinx-zynq-a9", "-smp", "1", "-m", "1G", "-nographic", "-monitor", "none",
             "-serial", "null", "-serial", "null", "-icount", "shift=0,sleep=off",
             "-accel", "tcg,one-insn-per-tb=on", "-d", "cpu,nochain", "-D", str(work / "qemu.log"),
             "-drive", f"if=mtd,format=raw,file={work / 'flash16.bin'}",
             "-device", f"loader,file={work / 'fsbl.bin'},addr=0,cpu-num=0"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
    # QEMU never stops by itself, and its log grows by ~300 bytes an instruction: stop it once there is enough
    deadline = time.monotonic() + args.timeout
    while qemu.poll() is None and time.monotonic() < deadline:
        if log.exists() and log.stat().st_size > args.count * 400:
            break
        time.sleep(0.2)
    qemu.kill()
    qemu.wait()

    ours = sim_trace(work / "sim.trace")
    theirs = qemu_trace(work / "qemu.log")
    n = min(len(ours), len(theirs))
    print(f"simulator {len(ours)} instructions, QEMU {len(theirs)}; comparing {n}")
    # The flags out of reset are UNKNOWN (QEMU sets Z): they are compared from the first time the two agree. A
    # register that differs is most often a device read the two model differently; after the first, only the path
    # (the pc sequence) is compared, which shows how far the code ran the same way regardless.
    flags_known = False
    first_data = None
    for i in range(n):
        a, b = ours[i], theirs[i]
        if a[0] != b[0]:
            if first_data is not None:
                print(f"registers first differ before instruction {first_data}:")
                print(show("simulator", ours[first_data]))
                print(show("QEMU     ", theirs[first_data]))
            print(f"the path differs at instruction {i}:")
            for k in range(max(0, i - 4), i):
                print(f"  {k}: pc {ours[k][0]:08x}")
            print(show("simulator", a))
            print(show("QEMU     ", b))
            return 1
        if first_data is None:
            flags_known = flags_known or (a[1] >> 28) == (b[1] >> 28)
            # the mode, the T, F, I, A bits, and NZCV once known; QEMU's dump has neither GE nor IT
            mask = 0xF00001FF if flags_known else 0x000001FF
            if (a[1] & mask) != (b[1] & mask) or a[2:] != b[2:]:
                first_data = i
    if first_data is not None:
        print(f"registers first differ before instruction {first_data}; the path is the same throughout:")
        print(show("simulator", ours[first_data]))
        print(show("QEMU     ", theirs[first_data]))
        return 0
    print("identical" + ("" if len(ours) == len(theirs) else " as far as both went"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
