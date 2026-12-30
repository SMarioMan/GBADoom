#!/usr/bin/env python3
"""Multi-map intense combat stress test suite for GBADoom ring-link multiplayer.

Requires a ROM built with `make RING_PERF=1` and patched with doom1.wad / doom2.wad,
plus the patched `mgba-link` binary supporting `--ring` up to 64 players.

Example:
  python3 tools/ring_stress_suite.py MAP07:16:1500:1 MAP01:24:1500:1 E1M3:24:1500:1
"""
import concurrent.futures
import json
import math
import os
import subprocess
import sys

MGBA_LINK = os.environ.get("MGBA_LINK", "/home/antigravity/mgba/build/mgba-link")
ELF_PATH = os.environ.get("GBADOOM_ELF", "GBADoom.elf")
PERF_WORDS = 297  # 9 header + 256 tic_sim (512 u16) + 32 win_hist (128 u8)

# GBA KEYINPUT bits (written as hex in mgba-link CSV)
KEY_A, KEY_B, KEY_START = 0x001, 0x002, 0x008
KEY_RIGHT, KEY_LEFT, KEY_UP, KEY_DOWN = 0x010, 0x020, 0x040, 0x080
KEY_R, KEY_L = 0x100, 0x200


def find_symbol_addr(elf_path, sym):
    out = subprocess.check_output(["arm-none-eabi-nm", elf_path], text=True)
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[2] == sym:
            return int(parts[0], 16)
    raise RuntimeError(f"Symbol {sym} not found in {elf_path} (did you build with make RING_PERF=1?)")


def make_combat_csv(path, n, frames, map_steps=0, td=1):
    rows = []

    def tap(f0, dur, slots, mask):
        for s in slots:
            rows.append((f0, s, mask))
            rows.append((f0 + dur, s, 0))

    all_slots = list(range(n))
    tap(150, 5, all_slots, KEY_START)
    tap(170, 5, all_slots, KEY_UP)     # Wrap to RING LINK DM
    tap(190, 5, all_slots, KEY_A)      # Enter lobby
    tap(220, 5, [0], KEY_A)            # Slot 0 becomes Host

    cur_f = 235
    if map_steps > 0:
        tap(cur_f, 4, [0], KEY_DOWN)
        cur_f += 10
        for _ in range(map_steps):
            tap(cur_f, 3, [0], KEY_RIGHT)
            cur_f += 8
        tap(cur_f, 4, [0], KEY_UP)
        cur_f += 10

    if td == 2:
        for _ in range(5):
            tap(cur_f, 3, [0], KEY_DOWN)
            cur_f += 7
        tap(cur_f, 3, [0], KEY_RIGHT)
        cur_f += 8
        for _ in range(5):
            tap(cur_f, 3, [0], KEY_UP)
            cur_f += 7

    # Allow extra discovery time for 32P-64P rings before Host presses Start
    discover_wait = 310 + (45 if n >= 32 else 0) + (40 if n >= 64 else 0)
    start_f = max(cur_f + 25, discover_wait)
    tap(start_f, 5, [0], KEY_A)

    combat_start = start_f + 20
    for f in range(combat_start, frames - 6, 12):
        phase = (f - combat_start) // 12
        for s in range(n):
            h = ((s * 2654435761) ^ (phase * 2246822519)) & 0xFFFFFFFF
            mask = 0
            if (phase + s) % 4 != 3:
                mask |= KEY_B
            mv = (h >> 4) & 7
            if mv in (0, 1, 2, 3, 4):
                mask |= KEY_UP
            elif mv == 5:
                mask |= KEY_DOWN
            if (h >> 8) & 1:
                mask |= KEY_R if ((h >> 9) & 1) else KEY_L
            turn = (h >> 10) & 3
            if turn == 1:
                mask |= KEY_LEFT
            elif turn == 2:
                mask |= KEY_RIGHT
            if (phase + s * 3) % 7 == 0:
                mask |= KEY_A
            rows.append((f, s, mask))
    rows.append((frames - 4, 0, 0))

    rows.sort()
    with open(path, "w") as fp:
        for f, s, m in rows:
            fp.write(f"{f},{s},{m:x}\n")


def pct(arr, p):
    if not arr:
        return 0.0
    s = sorted(arr)
    idx = min(len(s) - 1, int(math.ceil(p / 100.0 * len(s))) - 1)
    return s[max(0, idx)]


def run_case(args):
    name, rom, map_steps, n, frames, td, perf_addr = args
    csv = f"/tmp/stress_{name}_{n}p_td{td}.csv"
    make_combat_csv(csv, n, frames, map_steps=map_steps, td=td)
    cmd = [
        MGBA_LINK, "--rom", rom, "--hle",
        "--players", str(n), "--ring", "--frames", str(frames), "--input", csv,
        "--dump", hex(perf_addr), "--dump-words", str(PERF_WORDS),
    ]
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0 or not p.stdout.strip():
        return f"{name:5s} {n:2d}P(td={td}): ERROR rc={p.returncode} {p.stderr[:120]}"
    d = json.loads(p.stdout)
    w = d["nodes"][0]["dump"]
    tic_count, shots, expl, win_count = w[0], w[1], w[2], w[3]

    ntics = min(tic_count, 512)
    tic_ms = []
    for i in range(ntics):
        word = w[9 + (i >> 1)]
        val = (word & 0xFFFF) if (i & 1) == 0 else ((word >> 16) & 0xFFFF)
        tic_ms.append(val / 65.536)

    nwins = min(win_count, 128)
    win_hz = []
    for i in range(nwins):
        word = w[265 + (i >> 2)]
        val = (word >> ((i & 3) * 8)) & 0xFF
        win_hz.append(val * 3.5)

    pair_hz = [(win_hz[i] + win_hz[i + 1]) / 2.0 for i in range(len(win_hz) - 1)]
    if len(pair_hz) > 4:
        pair_hz = pair_hz[1:]

    pct35 = (100.0 * sum(1 for x in pair_hz if x >= 33.25) / len(pair_hz)) if pair_hz else 0.0
    avg_hz = (sum(pair_hz) / len(pair_hz)) if pair_hz else 0.0
    min_hz = min(pair_hz) if pair_hz else 0.0
    p01_hz = pct(pair_hz, 1)
    p05_hz = pct(pair_hz, 5)
    p10_hz = pct(pair_hz, 10)

    all_tics = [node["dump"][0] for node in d["nodes"]]
    sync_ok = (max(all_tics) - min(all_tics) <= 4) if all_tics else False

    return (
        f"{name:5s} {n:2d}P(td={td}): tics={tic_count:3d} wins={len(pair_hz):2d} sync={int(sync_ok)} | "
        f"shots={shots:4d} expl={expl:3d} | "
        f"avgHz={avg_hz:4.1f} [100%:{min_hz:4.1f} 99%:{p01_hz:4.1f} 95%:{p05_hz:4.1f} 90%:{p10_hz:4.1f}] @35Hz:{pct35:5.1f}% | "
        f"sim_ms[p50={pct(tic_ms,50):4.1f} p90={pct(tic_ms,90):4.1f} p95={pct(tic_ms,95):4.1f} p99={pct(tic_ms,99):4.1f} max={(max(tic_ms) if tic_ms else 0.0):4.1f}]"
    )


def main():
    perf_addr = find_symbol_addr(ELF_PATH, "gRingPerf")
    map_cfg = {
        "E1M1": ("/tmp/GBADoom1.gba", 0),
        "E1M3": ("/tmp/GBADoom1.gba", 2),
        "MAP01": ("/tmp/GBADoom2.gba", 0),
        "MAP07": ("/tmp/GBADoom2.gba", 6),
    }
    cases = []
    for spec in sys.argv[1:]:
        m, n, fr, td = spec.split(":")
        rom, steps = map_cfg[m]
        cases.append((m, rom, steps, int(n), int(fr), int(td), perf_addr))
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
        for r in ex.map(run_case, cases):
            print(r, flush=True)


if __name__ == "__main__":
    main()
