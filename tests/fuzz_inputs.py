# SPDX-License-Identifier: MIT
"""Feed damaged WAV, AIFF and FLAC files to lxaac: it must finish or report an error, never crash. Best with a program
built with -fsanitize=address,undefined, and for FLAC files with -DLXAAC_FUZZ, which ignores wrong checksums:
    make BUILD=fuzz CC=clang CFLAGS="-O1 -g -fsanitize=address,undefined -DLXAAC_FUZZ" LDFLAGS="-fsanitize=address,undefined"
    python3 tests/fuzz_inputs.py fuzz/lxaac FILE... [--seconds 40]"""
import os, random, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor

args = sys.argv[1:]
secs = 40
if "--seconds" in args:
    i = args.index("--seconds"); secs = float(args[i + 1]); del args[i:i + 2]
exe, seeds = os.path.abspath(args[0]), [open(f, "rb").read() for f in args[1:]]
end = time.time() + secs


def damage(r):
    d = bytearray(r.choice(seeds))
    for _ in range(r.choice([1, 1, 2, 5, 20])):
        k = r.randrange(6)
        p = r.randrange(min(len(d), 300)) if r.random() < 0.6 else r.randrange(len(d))
        if k == 0: d[p] = r.randrange(256)
        elif k == 1: d[p] ^= 1 << r.randrange(8)
        elif k == 2: d[p:p + 4] = r.choice([b"\xff\xff\xff\xff", b"\0\0\0\0", b"\x7f\xff\xff\xff", b"\xff\xff\xff\x7f", b"\0\0\0\x80"])
        elif k == 3: del d[p:p + r.randrange(1, 40)]
        elif k == 4: d[p:p] = bytes(r.randrange(256) for _ in range(r.randrange(1, 40)))
        elif r.random() < 0.3: del d[max(p, 12):]
        if len(d) < 4: d += b"\0" * 4
    return bytes(d)


def worker(n):
    r, runs, bad = random.Random(n), 0, 0
    while time.time() < end:
        d = damage(r)
        try:
            p = subprocess.run([exe, "-", "-o", "-", "--threads", "1", "--quiet"], input=d, capture_output=True, timeout=30)
            err = None if p.returncode in (0, 1) and b"Sanitizer" not in p.stderr and b"runtime error" not in p.stderr else p.stderr[-1500:].decode(errors="replace") + f" (exit code {p.returncode})"
        except subprocess.TimeoutExpired:
            err = "hangs"
        runs += 1
        if err:
            bad += 1
            open(f"fuzz_{n}_{runs}.bin", "wb").write(d)
            print(f"FAILED fuzz_{n}_{runs}.bin: {err}", flush=True)
            if bad > 1: break
    return runs, bad


n = max(1, (os.cpu_count() or 2) - 1)
with ThreadPoolExecutor(n) as ex:
    res = list(ex.map(worker, range(n)))
print(f"{sum(a for a, _ in res)} damaged files, {sum(b for _, b in res)} crashes")
sys.exit(any(b for _, b in res))
