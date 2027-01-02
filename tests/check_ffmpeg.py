# SPDX-License-Identifier: MIT
"""Decode what lxaac wrote with ffmpeg and compare it with the input: no decoder messages, exact length, channels in
place, sensible signal-to-noise ratio, tags.   python tests/check_ffmpeg.py build/lxaac   (needs ffmpeg, ffprobe, numpy)"""
import json, os, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
import numpy as np

EXE = os.path.abspath(sys.argv[1])


def signal(rate, ch, n):
    rng = np.random.default_rng([rate, ch, n])       # the same in every run
    t = np.arange(n) / rate
    hit = np.exp(-(t % 0.31) * 40)
    x = [0.15 * np.sin(2 * np.pi * 220 * (c + 1) * t) + 0.08 * np.sin(2 * np.pi * min(1870, rate / 5) * t + c) + 0.25 * hit * np.convolve(rng.uniform(-1, 1, n), [.25, .5, .25], "same") for c in range(ch)]
    if ch == 6:
        x[3] = 0.3 * np.sin(2 * np.pi * 50 * t)          # LFE
    return np.stack(x, 1).astype(np.float32)


def ff(args, data=None, level="warning"):
    return subprocess.run(["ffmpeg", "-v", level, "-nostdin" if data is None else "-y"] + args, input=data, capture_output=True)


def one(case):
    rate, ch, n, args, codec, ext = case
    name = f"{rate} Hz, {ch} ch, {n} samples, {' '.join(args)}, {codec}{ext}"
    x = signal(rate, ch, n)
    with tempfile.TemporaryDirectory() as d:
        layout = {1: "mono", 2: "stereo", 3: "3.0", 4: "4.0", 5: "5.0", 6: "5.1"}[ch]
        i, o = f"{d}/in{'.flac' if codec == 'flac' else '.wav'}", f"{d}/out{ext}"
        r = ff(["-f", "f32le", "-ar", str(rate), "-ch_layout", layout, "-i", "-", "-c:a", codec, "-metadata", "title=Tëst", "-metadata", "track=3", i], x.tobytes())
        if r.returncode:
            return name, "ffmpeg cannot make the input: " + r.stderr.decode()[-200:]
        r = subprocess.run([EXE, i, "-o", o, "--threads", "2"] + args, capture_output=True)
        if r.returncode:
            return name, "lxaac: " + r.stderr.decode()
        r = ff(["-i", o, "-f", "f32le", "-ar", str(rate), "-"], None, "error" if ext == ".aac" else "warning")
        if r.returncode or r.stderr.strip():
            return name, "decoder: " + r.stderr.decode()[-300:]
        y = np.frombuffer(r.stdout, np.float32).reshape(-1, ch)
        if ext == ".aac":
            y = y[1024:1024 + n]                          # no length in ADTS
            if len(y) != n:
                return name, f"{len(y)} samples instead of {n}"
        else:
            t = json.loads(subprocess.run(["ffprobe", "-v", "error", "-show_format", "-show_streams", "-of", "json", o], capture_output=True).stdout)
            tag, st = t["format"]["tags"], t["streams"][0]
            if tag.get("title") != "Tëst" or tag.get("track") != "3":
                return name, "tags: " + str(tag)
            out = int(st["sample_rate"])
            if abs(int(st["duration_ts"]) - n * out / rate) > (0 if out == rate else 1):
                return name, f"length {st['duration_ts']} at {out} Hz instead of {n} at {rate}"
            # ffmpeg itself does not cut the last packet to its length, not even in its own files
            if not -2 <= len(y) - n < 1024 * rate / out + 2:
                return name, f"{len(y)} samples instead of {n}"
        m = min(len(x), len(y))
        x, y = x[:m], y[:m]
        snr = 10 * np.log10((x ** 2).sum(0) / ((x - y) ** 2).sum(0))
        return name, None if snr.min() > 4 else "signal-to-noise ratio per channel " + str(snr.round(1))


cases = [(48000, 2, 48000 * 4 + 17, a, c, e) for a in (["-b", "96"], ["-b", "128", "-s"], ["-q", "3"], ["-b", "256"]) for c in ("pcm_s16le", "pcm_s24le", "flac") for e in (".m4a", ".aac")]
cases += [(r, ch, 3 * r, ["-b", str(64 * ch)], "pcm_f32le", ".m4a") for r in (44100, 48000) for ch in (1, 2, 3, 4, 5, 6)]
cases += [(r, 2, 2 * r + 5, [], "pcm_s16le", ".m4a") for r in (32000, 24000, 22050, 16000, 12000, 11025, 8000, 96000, 88200, 192000)]
cases += [(44100, 2, n, [], "pcm_s16le", ".m4a") for n in (2000, 5000, 44100)]
bad = 0
with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 3)) as ex:
    for name, err in ex.map(one, cases):
        if err:
            bad += 1
            print("FAILED", name, "-", err)


def decoded(x, rate, args):                              # 16 bit mono -> what a player gets
    w = subprocess.run(["ffmpeg", "-v", "error", "-f", "s16le", "-ar", str(rate), "-ac", "1", "-i", "-", "-f", "wav", "-"], input=x.astype("<i2").tobytes(), capture_output=True).stdout
    with tempfile.TemporaryDirectory() as d:
        subprocess.run([EXE, "-", "-o", f"{d}/o.m4a", "--quiet"] + args, input=w, check=True)
        return np.frombuffer(ff(["-i", f"{d}/o.m4a", "-f", "f32le", "-"]).stdout, np.float32).astype(float)


def extra(ok, name):
    global bad
    if not ok:
        bad += 1
        print("FAILED", name)


t, cut = np.arange(132300) / 44100, 61234                # a tone cut in two: no click at the seam after resampling
for rate in (32000, 48000):
    for part, t0 in ((t[:cut], 0), (t[cut:], cut / 44100)):
        y = decoded(9000 * np.sin(2 * np.pi * 441.3 * part), 44100, ["-b", "256", "--rate", str(rate)])[:int(len(part) * rate / 44100)]
        e = np.abs(y - 9000 / 32768 * np.sin(2 * np.pi * 441.3 * (t0 + np.arange(len(y)) / rate)))
        extra((e[:100] if t0 else e[-100:]).max() < 0.006, f"edge after resampling to {rate} Hz")
hits = np.random.default_rng(1).normal(0, 1, 132300) * np.where(np.arange(132300) % 8820 < 900, 9000, 60)
for limit in (12000, 16000, 17000):                       # drum hits: nothing above a chosen limit
    y = decoded(hits, 44100, ["-b", "64", "--lowpass", str(limit)])
    e, hz = np.abs(np.fft.rfft(y * np.hanning(len(y)))) ** 2, np.fft.rfftfreq(len(y), 1 / 44100)
    extra(e[hz > limit + 500].sum() < 1e-3 * e[(hz > limit - 3000) & (hz < limit - 500)].sum(), f"lowpass {limit}")


def snr(x, args, lo, hi):                                 # between lo and hi Hz, 3 s of sound
    y = decoded(x, 44100, args)[:len(t)] * 32768
    a, e = (np.abs(np.fft.rfft(v * np.hanning(len(t))))[3 * lo:3 * hi] ** 2 for v in (x, x - y))
    return 10 * np.log10(a.sum() / e.sum())


phase = 2 * np.pi * 466 * t + 0.3 * np.sin(2 * np.pi * 5 * t)      # brass with some noise: the low tones must stay clean
brass = sum(5000 / k * np.sin(k * phase + k * k) for k in range(1, 25)) + np.random.default_rng(2).normal(0, 300, len(t))
extra(snr(brass, ["-b", "48"], 0, 1000) > 24, "low tones")
pulse = sum(1200 * np.cos(2 * np.pi * 82 * k * t) for k in range(5, 13)) * (1 - 0.5 * ((6.1 * t) % 1))      # a low chord that pulses: no attacks
hit = np.random.default_rng(3).normal(0, 5000, len(t)) * np.exp(-60 * (t % 0.25))           # loud bass, two soft tones above it, drum hits
bass = 16000 * np.sin(2 * np.pi * 50 * t) + 900 * np.sin(2 * np.pi * 437 * t) + 900 * np.sin(2 * np.pi * 611 * t) + hit
for args in (["-b", "48"], ["-b", "48", "--slow"]):
    extra(snr(pulse, args, 300, 1000) > 45, "pulsing chord " + " ".join(args))
    extra(snr(bass, args, 300, 800) > 23, "tones above bass " + " ".join(args))


def stereo(x, args):                                      # kbit/s and what a player gets
    with tempfile.TemporaryDirectory() as d:
        ff(["-y", "-f", "f32le", "-ar", "44100", "-ac", "2", "-i", "-", f"{d}/i.wav"], x.astype(np.float32).tobytes())
        subprocess.run([EXE, f"{d}/i.wav", "-o", f"{d}/o.m4a", "--quiet"] + args, check=True)
        y = np.frombuffer(ff(["-i", f"{d}/o.m4a", "-f", "f32le", "-"]).stdout, np.float32).reshape(-1, 2).astype(float)
        return os.path.getsize(f"{d}/o.m4a") * 8 / len(x) * 44.1, y[:len(x)]


noise = np.random.default_rng(4).normal(0, 0.1, (132300, 2))           # pure noise costs little, keeps its level and its width
rate, y = stereo(noise, ["-q", "3"])
extra(rate < 80 and abs(20 * np.log10(y.std() / noise.std())) < 0.5 and abs(np.corrcoef(y.T)[0, 1]) < 0.1, f"noise, {rate:.0f} kbit/s")
rate, y = stereo(noise[:, [0, 0]], ["-q", "3"])
extra(np.corrcoef(y.T)[0, 1] > 0.9, "noise in the middle")
print(f"{len(cases)} files, {bad} failed")
sys.exit(bad != 0)
