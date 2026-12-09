"""Usage: python3 prepare.py SOURCES.toml SOURCE_DIR OUT_DIR [--fetch]"""
import struct
import sys
import tomllib
import urllib.parse
import urllib.request
from pathlib import Path

import numpy as np

RATE = 22050
ONSET_SHARE = 0.1
LEAD_S = 0.002
LOOP_START_S = 0.12
LOOP_S = 0.6
MATCH_PERIODS = 8
FLATTEN_S = 0.030
XFADE_S = 0.020
NOTE_MIN_S = 0.4
NOTE_FLOOR_DB = -30
TRACK_HOP_S = 0.0025
TRACK_CENTS = 100
TREND_S = 0.150
TRACK_PERIODS = 2
ATTACK_TRACK_S = (0.10, 0.15)
ATTACK_SMOOTH_S = 0.020
ATTACK_BOOST = 4.0
LEVEL_TARGET = 0.63
STEADY_FRAME_S = 0.1
STEADY_LEN_S = (0.1, 0.2)
STEADY_TAIL_S = 0.5
STEADY_XFADE_S = 0.04


def read_aiff(path):
    data = Path(path).read_bytes()
    if data[:4] != b"FORM" or data[8:12] != b"AIFF":
        raise ValueError(f"{path}: not an AIFF file")
    p, comm, ssnd = 12, None, None
    while p + 8 <= len(data):
        cid, size = data[p:p + 4], struct.unpack(">I", data[p + 4:p + 8])[0]
        body = data[p + 8:p + 8 + size]
        if cid == b"COMM":
            comm = body
        elif cid == b"SSND":
            ssnd = body
        p += 8 + size + (size & 1)
    if comm is None or ssnd is None:
        raise ValueError(f"{path}: missing COMM or SSND")
    channels, frames, bits = struct.unpack(">hIh", comm[:8])
    if bits != 16:
        raise ValueError(f"{path}: {bits}-bit samples, expected 16")
    exp, mant = struct.unpack(">HQ", comm[8:18])
    rate = mant * 2.0 ** ((exp & 0x7FFF) - 16383 - 63)
    offset = struct.unpack(">I", ssnd[:4])[0]
    pcm = np.frombuffer(ssnd[8 + offset:8 + offset + frames * channels * 2], dtype=">i2").astype(float) / 32768
    return pcm.reshape(-1, channels).mean(axis=1), rate


def read_wav(path):
    data = Path(path).read_bytes()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(f"{path}: not a WAV file")
    p, fmt, pcm = 12, None, None
    while p + 8 <= len(data):
        cid, size = data[p:p + 4], struct.unpack("<I", data[p + 4:p + 8])[0]
        if cid == b"fmt ":
            fmt = struct.unpack("<HHIIHH", data[p + 8:p + 24])
        elif cid == b"data":
            pcm = data[p + 8:p + 8 + size]
        p += 8 + size + (size & 1)
    if fmt is None or pcm is None:
        raise ValueError(f"{path}: missing fmt or data")
    kind, channels, rate, _, _, bits = fmt
    if kind != 1 or bits not in (16, 24):
        raise ValueError(f"{path}: {bits}-bit format {kind}, expected 16- or 24-bit PCM")
    if bits == 16:
        x = np.frombuffer(pcm[:len(pcm) // 2 * 2], dtype="<i2").astype(float) / 32768
    else:
        b = np.frombuffer(pcm[:len(pcm) // 3 * 3], dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = b[:, 0] | b[:, 1] << 8 | b[:, 2] << 16
        x = np.where(v >= 1 << 23, v - (1 << 24), v).astype(float) / (1 << 23)
    return x[:len(x) // channels * channels].reshape(-1, channels).mean(axis=1), float(rate)


def read_source(path):
    return read_wav(path) if str(path).lower().endswith(".wav") else read_aiff(path)


def resample(x, rate, to):
    n = int(round(len(x) * to / rate))
    X = np.fft.rfft(x)
    keep = min(len(X), n // 2 + 1)
    Y = np.zeros(n // 2 + 1, dtype=complex)
    Y[:keep] = X[:keep]
    Y[int(0.45 * n):] = 0
    return np.fft.irfft(Y, n) * n / len(x)


def f0_of(x, rate, lo=40.0, hi=2000.0):
    big = 1 << 18
    spec = np.abs(np.fft.rfft((x - x.mean()) * np.hanning(len(x)), big))
    freqs = np.fft.rfftfreq(big, 1 / rate)
    hi = min(hi, rate / 10)

    def score(c):
        return sum(np.interp(c * k, freqs, spec) for k in range(1, 6))

    best = max(np.arange(lo, hi, 0.5), key=score)
    best = max(np.arange(best - 0.5, best + 0.5, 0.05), key=score)
    return max(np.arange(best - 0.05, best + 0.05, 0.01), key=score)


def notes_in_run(x, rate):
    hop = 1024
    env = np.array([np.sqrt(np.mean(x[i:i + hop] ** 2)) for i in range(0, len(x) - hop, hop)])
    on = env > env.max() * 10 ** (NOTE_FLOOR_DB / 20)
    spans, i = [], 0
    while i < len(on):
        if on[i]:
            j = i
            while j < len(on) and on[j]:
                j += 1
            if (j - i) * hop > NOTE_MIN_S * rate:
                spans.append((i * hop, j * hop))
            i = j
        else:
            i += 1
    return spans


def octave_distance(got_hz, midi):
    m = 69 + 12 * np.log2(got_hz / 440)
    exact = abs(m - midi)
    return exact if exact <= 0.5 else 1 + min(abs(m + 12 * k - midi) for k in (-1, 1))


def pick_note(x, rate, midi, name):
    spans = notes_in_run(x, rate)
    if not spans:
        raise ValueError(f"{name}: no notes found")

    def distance(span):
        a, b = span
        return octave_distance(f0_of(x[a + (b - a) // 4:b - (b - a) // 4][:1 << 15], rate), midi)

    d = [distance(s) for s in spans]
    k = int(np.argmin(d))
    if d[k] > 1.5:
        raise ValueError(f"{name}: no note within half a semitone of {midi}")
    a, b = spans[k]
    return x[max(0, a - 1024):b]


def trim_onset(note, rate, share=None):
    share = ONSET_SHARE if share is None else share
    sus = np.sqrt(np.mean(note[len(note) // 4:-len(note) // 4] ** 2))
    env = np.convolve(np.abs(note), np.ones(64) / 64, mode="same")
    onset = int(np.argmax(env > share * sus))
    lead = int(LEAD_S * rate)
    out = note[max(0, onset - lead):].copy()
    out[:lead] *= np.linspace(0, 1, lead)
    return out


def pitch_track(x, rate, f0):
    hop = int(TRACK_HOP_S * rate)
    w = int(TRACK_PERIODS * rate / f0)
    lags = rate / f0 * 2 ** (np.linspace(-TRACK_CENTS, TRACK_CENTS, 81) / 1200)
    loud = np.sqrt(np.mean(x ** 2))
    pos, hz = [], []
    for c in range(w, len(x) - w - int(lags[-1]) - 2, hop):
        a = x[c - w // 2:c + w // 2]
        pos.append(c)
        if np.sqrt(np.mean(a ** 2)) < 0.05 * loud:
            hz.append(np.nan)
            continue
        r = []
        for lag in lags:
            i, f = int(lag), lag - int(lag)
            b = x[c - w // 2 + i:c + w // 2 + i] * (1 - f) + x[c - w // 2 + i + 1:c + w // 2 + i + 1] * f
            r.append(np.dot(a, b) / (np.linalg.norm(a) * np.linalg.norm(b) + 1e-12))
        k = int(np.argmax(r))
        if 0 < k < len(r) - 1:
            den = r[k - 1] - 2 * r[k] + r[k + 1]
            k = k + (0.5 * (r[k - 1] - r[k + 1]) / den if den else 0.0)
        lag = np.interp(k, np.arange(len(lags)), lags)
        hz.append(rate / lag)
    return np.array(pos), np.array(hz)


def flatten_pitch(x, rate, root):
    pos, hz = pitch_track(x, rate, root)
    ok = ~np.isnan(hz)
    if ok.sum() < 2:
        return x
    cents = np.interp(np.arange(len(x)), pos[ok], 1200 * np.log2(hz[ok] / root))

    def smooth(seconds):
        k = int(seconds * rate)
        return np.convolve(np.pad(cents, k // 2, mode="edge"), np.ones(k) / k, mode="valid")[:len(x)]

    t = np.arange(len(x)) / rate
    near = np.clip((ATTACK_TRACK_S[1] - t) / (ATTACK_TRACK_S[1] - ATTACK_TRACK_S[0]), 0, 1)
    trend = near * smooth(ATTACK_SMOOTH_S) + (1 - near) * smooth(TREND_S)
    speed = 2 ** (-trend / 1200)
    out_of_in = np.concatenate(([0.0], np.cumsum(1 / speed)))[:len(x)]
    n = int(out_of_in[-1])
    u = np.interp(np.arange(n), out_of_in, np.arange(len(x)))
    return np.interp(u, np.arange(len(x)), x)


def level_attack(x, rate, end):
    k = int(0.005 * rate)
    env = np.sqrt(np.convolve(x ** 2, np.ones(k) / k, mode="same")) + 1e-12
    body = env[end:end + int(LOOP_S * rate)]
    gain = np.clip(LEVEL_TARGET * np.median(body) / env, 1.0, ATTACK_BOOST)
    ease = int(0.02 * rate)
    gain[end:] = 1.0
    gain[end - ease:end] = 1 + (gain[end - ease:end] - 1) * np.linspace(1, 0, ease)
    gain = np.convolve(np.pad(gain, k // 2, mode="edge"), np.ones(k) / k, mode="valid")[:len(x)]
    out = x * gain
    lead = int(LEAD_S * rate)
    out[:lead] = x[:lead] * gain[lead]
    return out


def match_loop(x, rate, f0):
    per = rate / f0
    a0 = int(LOOP_START_S * rate)
    b0 = a0 + int(LOOP_S * rate)
    w = int(per * MATCH_PERIODS)
    fade = int(XFADE_S * rate)
    if b0 + int(8 * per) + w > len(x):
        raise ValueError(f"note too short for a {LOOP_S} s loop")
    best, ba, bb = -2.0, a0, b0
    for a in range(max(fade, int(a0 - 4 * per)), int(a0 + 4 * per), max(1, int(per / 8))):
        ref = x[a:a + w]
        nr = np.linalg.norm(ref) + 1e-12
        for e in range(int(b0 - 8 * per), int(b0 + 8 * per)):
            c = x[e:e + w]
            r = np.dot(ref, c) / (nr * (np.linalg.norm(c) + 1e-12))
            if r > best:
                best, ba, bb = r, a, e
    return ba, bb


def level_loop(x, start, end, rate):
    k = int(FLATTEN_S * rate)
    lo, hi = max(0, start - k), min(len(x), end + k)
    env = np.sqrt(np.convolve(x[lo:hi] ** 2, np.ones(k) / k, mode="same")) + 1e-9
    gain = np.median(env[start - lo:end - lo]) / env
    ramp = np.clip(np.arange(hi - lo) - (start - lo - k), 0, k) / k
    out = x.copy()
    out[lo:hi] *= 1 + (gain - 1) * ramp
    return out


def crossfade_seam(x, start, end, rate):
    n = min(int(XFADE_S * rate), end - start - 1, start)
    t = np.linspace(0, 1, n)
    out = x.copy()
    out[end - n:end] = x[end - n:end] * (1 - t) + x[start - n:start] * t
    return out


def harmonic_levels(x, rate, f0, a, b):
    w = int(STEADY_FRAME_S * rate)
    win = np.hanning(w)
    k = np.arange(1, int(0.45 * rate / f0) + 1)
    basis = np.exp(-2j * np.pi * np.outer(k, np.arange(w)) * f0 / rate) * win
    power = np.zeros(len(k))
    frames = 0
    for i in range(a, b - w, w // 2):
        power += np.abs(basis @ x[i:i + w]) ** 2
        frames += 1
    return 2 * np.sqrt(power / max(frames, 1)) / win.sum()


def harmonic_phases(x, rate, f, at, count):
    w = int(4 * rate / f)
    n = np.arange(-w, 0)
    k = np.arange(1, count + 1)
    proj = (np.exp(-2j * np.pi * np.outer(k, n) * f / rate) * np.hanning(w)) @ x[at - w:at]
    return np.angle(proj)


def loop_period_count(rate, f0):
    lo, hi = (int(s * rate) for s in STEADY_LEN_S)

    def cents(n):
        return abs(np.log2(max(1, round(n * f0 / rate)) * rate / n / f0))

    n = min(range(lo, hi + 1), key=cents)
    return n, round(n * f0 / rate)


def steady_loop(x, rate, f0, start):
    n, periods = loop_period_count(rate, f0)
    f = periods * rate / n
    levels = harmonic_levels(x, rate, f0, start, len(x) - int(STEADY_TAIL_S * rate))
    phases = harmonic_phases(x, rate, f, start, len(levels))
    fade = int(STEADY_XFADE_S * rate)
    t = np.arange(-fade, n) / rate
    k = np.arange(1, len(levels) + 1)
    synth = (levels[:, None] * np.cos(2 * np.pi * np.outer(k, t) * f + phases[:, None])).sum(axis=0)
    body = x[start:start + int(LOOP_S * rate)]
    synth *= np.sqrt(np.mean(body ** 2) / np.mean(synth[fade:] ** 2))
    out = np.concatenate((x[:start], synth[fade:]))
    ramp = np.linspace(0, 1, fade)
    out[start - fade:start] = x[start - fade:start] * (1 - ramp) + synth[:fade] * ramp
    return out, f, start, start + n


def build_zone(x, rate, midi=None, onset_share=None, steady=False):
    if rate != RATE:
        x = resample(x, rate, RATE)
    x = trim_onset(x, RATE, onset_share)
    body = x[int(LOOP_START_S * RATE):int((LOOP_START_S + LOOP_S) * RATE)]
    f0 = f0_of(body, RATE)
    if midi is not None and abs(69 + 12 * np.log2(f0 / 440) - midi) > 0.5:
        want = 440 * 2 ** ((midi - 69) / 12)
        f0 = f0_of(body, RATE, want / 2 ** (1 / 12), want * 2 ** (1 / 12))
    x = flatten_pitch(x, RATE, f0)
    if steady:
        start = int(LOOP_START_S * RATE)
        x, f0, start, end = steady_loop(level_attack(x, RATE, start), RATE, f0, start)
        return x, f0, start, end
    start, end = match_loop(x, RATE, f0)
    x = level_attack(x, RATE, start)
    x = level_loop(x, start, end, RATE)
    x = crossfade_seam(x, start, end, RATE)
    return x[:end], f0, start, end


def root_to_midi(hz):
    m = 69 + 12 * np.log2(hz / 440)
    note = int(np.floor(m))
    return note, int(round((m - note) * 2 ** 32)) & 0xFFFFFFFF


def write_wav(path, samples_u8, root_hz, loop_start, loop_end):
    note, frac = root_to_midi(root_hz)
    fmt = struct.pack("<HHIIHH", 1, 1, RATE, RATE, 1, 8)
    smpl = struct.pack("<9I", 0, 0, int(round(1e9 / RATE)), note, frac, 0, 0, 1, 0)
    smpl += struct.pack("<6I", 0, 0, loop_start, loop_end - 1, 0, 0)
    data = bytes(samples_u8)
    chunks = b"fmt " + struct.pack("<I", len(fmt)) + fmt
    chunks += b"smpl" + struct.pack("<I", len(smpl)) + smpl
    chunks += b"data" + struct.pack("<I", len(data)) + data + (b"\0" if len(data) & 1 else b"")
    Path(path).write_bytes(b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks)


def to_u8(x, gain):
    return np.clip(np.round(x * gain * 127) + 128, 1, 255).astype(np.uint8)


def prepare(sources, src_dir, out_dir, fetch=False):
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    built = []
    for z in sources["zone"]:
        src = Path(src_dir) / z["source"]
        if not src.exists() and fetch:
            url = urllib.parse.quote(z["url"], safe=":/")
            urllib.request.urlretrieve(url, src)
        x, rate = read_source(src)
        group = sources.get("group", {}).get(z["group"], {})
        samples, root, start, end = build_zone(pick_note(x, rate, z["note"], z["source"]), rate, z["note"],
                                               group.get("onset_share"), group.get("steady_loop", False))
        samples = samples / (np.sqrt(np.mean(samples[start:end] ** 2)) + 1e-12)
        built.append((z, samples, root, start, end))
    report = []
    for group in sorted({z["group"] for z in sources["zone"]}):
        members = [b for b in built if b[0]["group"] == group]
        gain = 1 / max(np.abs(s).max() for _, s, _, _, _ in members)
        for z, samples, root, start, end in members:
            write_wav(out_dir / z["out"], to_u8(samples, gain), root, start, end)
            report.append(f"{z['out']}: root {root:.2f} Hz, loop {start}-{end} ({(end - start) / RATE:.3f} s), {len(samples)} bytes")
    return report


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    sources = tomllib.loads(Path(argv[1]).read_text())
    for line in prepare(sources, argv[2], argv[3], fetch="--fetch" in argv):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
