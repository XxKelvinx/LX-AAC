# SPDX-License-Identifier: MIT
"""The program around the encoder: speaker layouts, names of the output, tags, damaged and unusual input.
python tests/check_cli.py build/lxaac   (needs nothing else)"""
import os, random, struct, subprocess, sys, tempfile, time

EXE = os.path.abspath(sys.argv[1])
bad = 0


def check(ok, what):
    global bad
    if not ok:
        bad += 1
        print("FAILED", what)


def run(*a, **k):
    return subprocess.run([EXE, *a], capture_output=True, **k)


N = 9000
r = random.Random(1)
SP = [[int(4000 * r.uniform(-1, 1)) for _ in range(N)] for _ in range(6)]      # one noise per speaker: L R C LFE Ls Rs
ZERO = [0] * N


def pcm(ch):
    return struct.pack("<%dh" % (N * len(ch)), *(v for t in zip(*ch) for v in t))


def wav(ch, mask=0, rate=48000):
    d = pcm(ch)
    n = len(ch)
    f = struct.pack("<HHIIHHHHI", 0xFFFE, n, rate, rate * 2 * n, 2 * n, 16, 22, 16, mask) + b"\1\0\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71"
    return b"RIFF" + struct.pack("<I", 60 + len(d)) + b"WAVEfmt " + struct.pack("<I", 40) + f + b"data" + struct.pack("<I", len(d)) + d


def crc(d, poly, bits):
    c = 0
    for b in d:
        c ^= b << (bits - 8)
        for _ in range(8):
            c = (c << 1 ^ (poly if c >> (bits - 1) & 1 else 0)) & ((1 << bits) - 1)
    return c


def flac(ch, tags=(), rate=48000):
    """Uncompressed blocks of 1000 samples"""
    n, out = len(ch), b"fLaC"
    v = struct.pack("<II", 0, len(tags)) + b"".join(struct.pack("<I", len(t)) + t for t in (s.encode() for s in tags))
    out += b"\0\0\0\x22" + struct.pack(">HH", 1000, 1000) + bytes(6) + (rate << 44 | (n - 1) << 41 | 15 << 36 | N).to_bytes(8, "big") + bytes(16)
    out += b"\x84" + len(v).to_bytes(3, "big") + v
    for k in range(N // 1000):
        h = b"\xff\xf8\x70" + bytes([(n - 1) << 4 | 8, k]) + struct.pack(">H", 999)
        f = h + bytes([crc(h, 7, 8)]) + b"".join(b"\x02" + struct.pack(">1000h", *c[1000 * k:1000 * k + 1000]) for c in ch)
        out += f + struct.pack(">H", crc(f, 0x8005, 16))
    return out


def aac(data, *a):
    p = run("-", "-o", "-", "--quiet", "--threads", "1", *a, input=data)
    return p.stdout if p.returncode == 0 else p.stderr.decode()


L, R, C, W, A, B = SP
six = lambda *c: aac(wav(c, 0x3F), "-b", "256")
five = lambda *c: aac(wav(c, 0x37), "-b", "256")
for name, mask, ch, want in [
    ("5.1", 0x3F, SP, six(*SP)), ("5.1 side", 0x60F, SP, six(*SP)), ("5.1 without mask", 0, SP, six(*SP)),
    ("2.1", 0xB, [L, R, W], six(L, R, ZERO, W, ZERO, ZERO)), ("3.1", 0xF, [L, R, C, W], six(L, R, C, W, ZERO, ZERO)),
    ("4.1", 0x3B, [L, R, W, A, B], six(L, R, ZERO, W, A, B)), ("quad", 0x33, [L, R, A, B], five(L, R, ZERO, A, B)),
    ("quad side", 0x603, [L, R, A, B], five(L, R, ZERO, A, B)), ("4 without mask", 0, [L, R, A, B], five(L, R, ZERO, A, B)),
    ("wrong mask", 0x3, [L, R, A, B], five(L, R, ZERO, A, B)),
]:
    check(isinstance(want, bytes) and len(want) > 1000 and aac(wav(ch, mask), "-b", "256") == want, "WAV layout " + name)
four = aac(wav([L, R, C, A], 0x107), "-b", "256")
check(isinstance(four, bytes) and four[3] >> 6 | (four[2] & 1) << 2 == 4, "WAV layout 4.0")
check(aac(flac([L, R, C, A], ["WAVEFORMATEXTENSIBLE_CHANNEL_MASK=0x107"]), "-b", "256") == four, "FLAC layout 4.0")
check(aac(flac([L, R, W], ["WAVEFORMATEXTENSIBLE_CHANNEL_MASK=0xB"]), "-b", "256") == six(L, R, ZERO, W, ZERO, ZERO), "FLAC layout 2.1")
check(aac(flac([L, R, A, B]), "-b", "256") == five(L, R, ZERO, A, B), "FLAC layout quad")
check("speaker layout" in str(aac(wav(SP, 0x707))), "layout 6.0 must be refused")
check("damaged" in str(aac(flac([L], rate=0))), "FLAC with sample rate 0")
check(isinstance(aac(wav([L], rate=1000)), bytes), "sample rate 1000")
w = wav([L, R]); at = w.index(b"data") + 4               # written to a pipe: the length of the audio is not known
for riff in (0, 8, 60, len(w) - 8, 0x7FFFFFFF, 0xFFFFFFFF):
    for data in (0, 0x7FFFFFFF, 0xFFFFFFFF):
        check(aac(w[:4] + struct.pack("<I", riff) + w[8:at] + struct.pack("<I", data) + w[at + 4:]) == aac(w), f"WAV with open length {riff:x} {data:x}")
check("no audio" in str(aac(w[:at] + bytes(4) + b"LIST" + struct.pack("<I", 4) + b"INFO")), "empty WAV with tags")

with tempfile.TemporaryDirectory() as d:
    p = lambda *a: os.path.join(d, *a)
    for i in range(4):
        os.mkdir(p(f"D{i}"))
        open(p(f"D{i}", "01.wav" if i < 3 else "01.flac"), "wb").write(wav([SP[i]]) if i < 3 else flac([SP[i]]))
    r = run(p("D0"), p("D1"), p("D2"), p("D3"), "-o", p("out"), "--threads", "4")
    check(r.returncode == 0 and sorted(os.listdir(p("out"))) == ["01.flac.m4a", "01.m4a", "01.wav (2).m4a", "01.wav.m4a"], "names: " + str(sorted(os.listdir(p("out")))))
    os.mkdir(p("many"))                              # names that are taken in every way, and many of them
    for i in range(3000):
        os.mkdir(p("many", str(i)))
        open(p("many", str(i), ["a.wav", "A.WAV", "a.wav (2).wav"][i % 3]), "wb").write(b"no audio")
    t = time.time()
    r = run(p("many"), "-o", p("out3"))
    check(time.time() - t < 60 and b"3000 of 3000" not in r.stderr and b"3000 failed" in r.stderr, "3000 files with the same name")
    check(len({open(p("out", n), "rb").read() for n in os.listdir(p("out"))}) == 4, "every file its own content")

    open(p("t.flac"), "wb").write(flac([L], ["TITLE=One", "ALBUM ARTIST=Somebody", "YEAR=1999"]))
    run(p("t.flac"), "-o", p("a.m4a"))
    run(p("t.flac"), "-o", p("b.m4a"), "--album-artist", "", "--date", "")
    a, b = open(p("a.m4a"), "rb").read(), open(p("b.m4a"), "rb").read()
    check(b"aART" in a and b"Somebody" in a and b"1999" in a and b"One" in a, "tags are kept")
    check(b"Somebody" not in b and b"1999" not in b and b"One" in b, "removed tags stay away")
    r = run(p("t.flac"), "-o", p("c.m4a"), "--tag=LossyWav=5", "--tag", "My tag=a=b \u00e4", "--tag", "YEAR=2001", "--tag", "artist=A", "--tag", "ARTIST=B")
    c = open(p("c.m4a"), "rb").read()
    check(r.returncode == 0 and b"LOSSYWAV" in c and b"MY TAG" in c and "a=b \u00e4".encode() in c and b"2001" in c and b"1999" not in c and b"A; B" in c and b"One" in c, "own tags")
    check(run(p("t.flac"), "-o", p("e.m4a"), "--tag", "no value").returncode == 2 and run(p("t.flac"), "--slow=1").returncode == 2, "wrong --tag")

    if os.name == "posix" and os.getuid():
        os.chmod(p("D1"), 0)
        r = run(d, "-o", p("out2") + "/")
        os.chmod(p("D1"), 0o700)
        check(r.returncode == 1 and b"cannot open the folder" in r.stderr, "folder without permission")
    r = run(p("missing.wav"))
    check(r.returncode == 1 and b"not found" in r.stderr, "missing file")
print("command line:", f"{bad} failed" if bad else "all correct")
sys.exit(bad != 0)
