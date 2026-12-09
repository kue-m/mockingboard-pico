"""Usage: python3 compat.py [--known LIMITS.toml --pack NAME] AUDITION CAPTURE.vgm [CAPTURE.vgm ...]"""
import os
import subprocess
import sys
import tempfile
import tomllib
import wave

import numpy as np

AY_CLOCK = 1020484
RATE = 50000
VGM_RATE = 44100
BLOCK = 256
FLOOR = 0.02
NOTE_DB = 6.0
LOUD_DB = 3.0
PITCH_CENTS = 25.0
HELD_MIN = 0.050
TRIM_START = 2 * BLOCK
TRIM_END = BLOCK + 64
MIN_PERIOD = 4
AUDIO_RATE_ENV = 200
OCTAVE_MARGIN = 0.1


def parse_vgm(data):
    version = int.from_bytes(data[8:12], "little")
    p = 0x34 + int.from_bytes(data[0x34:0x38], "little") if version >= 0x150 else 0x40
    t = 0
    out = []
    while p < len(data):
        c = data[p]
        if c == 0xA0:
            out.append((t, data[p + 1] >> 7, data[p + 1] & 0x7F, data[p + 2]))
            p += 3
        elif c == 0x61:
            t += int.from_bytes(data[p + 1:p + 3], "little")
            p += 3
        elif c == 0x62:
            t += 735
            p += 1
        elif c == 0x63:
            t += 882
            p += 1
        elif 0x70 <= c <= 0x7F:
            t += (c & 0x0F) + 1
            p += 1
        else:
            break
    return out


def channel_spans(events, chip, ch, total):
    regs = [0] * 16
    spans = []
    cur = None

    def state():
        tp = regs[2 * ch] | (regs[2 * ch + 1] & 0x0F) << 8
        tone = not (regs[7] >> ch) & 1
        noise = not (regs[7] >> (ch + 3)) & 1
        vol = regs[8 + ch]
        env = vol & 0x10
        envp = regs[11] | regs[12] << 8
        if not (tone or noise) or not (env or vol & 0x0F):
            return None
        revoiced = tone and not noise and tp >= MIN_PERIOD and not (env and envp < AUDIO_RATE_ENV)
        return (tp, tone, noise, vol, envp if env else 0, revoiced)

    for t, c, r, v in events:
        if c != chip or r > 13:
            continue
        before = state()
        regs[r] = v
        after = state()
        if after != before:
            s = t * RATE // VGM_RATE
            if cur is not None:
                spans.append((cur[0], s, cur[1][0], cur[1][5]))
            cur = (s, after) if after is not None else None
    if cur is not None:
        spans.append((cur[0], total, cur[1][0], cur[1][5]))
    return spans


def held_notes(events, chip, ch, total):
    notes = []
    for s, e, tp, rv in channel_spans(events, chip, ch, total):
        if not rv:
            continue
        if notes and notes[-1][2] == tp and notes[-1][1] == s:
            notes[-1] = (notes[-1][0], e, tp)
        else:
            notes.append((s, e, tp))
    return notes


def render(audition, vgm, args):
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "r.wav")
        res = subprocess.run([audition, "--pwm", *args, vgm, out], check=True, capture_output=True, text=True)
        clamped = int(res.stdout.split("clamped ")[1].split(",")[0])
        limited = int(res.stdout.split("limited ")[1])
        w = wave.open(out)
        x = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16).reshape(-1, 2).astype(np.float64)
    return x, clamped, limited


def period_samples(tp):
    return RATE * 16 * tp / AY_CLOCK


def tone_rms(x, tp):
    p = max(2, int(round(period_samples(tp)))) if tp else BLOCK
    if len(x) <= p:
        return 0.0
    c = np.concatenate(([0.0], np.cumsum(x)))
    hp = x[p:] - (c[p + 1:] - c[1:-p]) / p
    return float(np.sqrt((hp ** 2).mean()))


def measurable(s, e, tp):
    a, b = s + TRIM_START, e - TRIM_END
    return a, b, (b - a) >= max(2 * BLOCK, 2 * period_samples(tp) if tp else 0)


def span_levels(stock, pack, spans):
    rows = []
    for s, e, tp, _ in spans:
        a, b, ok = measurable(s, e, tp)
        if ok:
            rows.append((tone_rms(stock[a:b], tp), tone_rms(pack[a:b], tp), b - a, s))
    return rows


def note_check(rows):
    loudest = max((r[0] for r in rows), default=0.0)
    checked = [r for r in rows if r[0] > FLOOR * loudest]
    missing = [r[3] for r in checked if r[1] < r[0] * 10 ** (-NOTE_DB / 20)]
    return len(checked), missing


def loudness_db(rows):
    loudest = max((r[0] for r in rows), default=0.0)
    checked = [r for r in rows if r[0] > FLOOR * loudest]
    if not checked:
        return 0.0
    w = np.array([r[2] for r in checked], dtype=np.float64)
    s = np.array([r[0] for r in checked]) ** 2
    p = np.array([r[1] for r in checked]) ** 2
    return float(10 * np.log10((p * w).sum() / (s * w).sum() + 1e-30))


def autocorr(x, lag):
    i = int(lag)
    f = lag - i
    n = len(x) - i - 1
    a = x[:n]
    b = x[i:i + n] * (1 - f) + x[i + 1:i + 1 + n] * f
    return float(np.dot(a, b) / (np.sqrt(np.dot(a, a) * np.dot(b, b)) + 1e-12))


def measure_period(x, expected):
    lags = np.arange(expected * 0.97, expected * 1.03, max(expected * 0.001, 0.02))
    r = np.array([autocorr(x, L) for L in lags])
    k = int(np.argmax(r))
    if 0 < k < len(r) - 1:
        den = r[k - 1] - 2 * r[k] + r[k + 1]
        shift = 0.5 * (r[k - 1] - r[k + 1]) / den if den else 0.0
        return lags[k] + shift * (lags[1] - lags[0]), r[k]
    return lags[k], r[k]


def pitch_check(sig, notes):
    rows = []
    for s, e, tp in notes:
        a, b = s + TRIM_START, e - TRIM_END
        f0 = AY_CLOCK / (16 * tp)
        period = RATE / f0
        if (b - a) / RATE < HELD_MIN or (b - a) < 4 * period or f0 > RATE / 4:
            continue
        x = sig[a:b] - sig[a:b].mean()
        if np.dot(x, x) == 0:
            rows.append((s, f0, float("inf"), 0.0, 0.0))
            continue
        measured, r = measure_period(x, period)
        cents = 1200 * np.log2(period / measured)
        rows.append((s, f0, cents, r, autocorr(x, period / 2)))
    return rows


def pitch_fails(rows):
    return [row for row in rows if abs(row[2]) > PITCH_CENTS or row[4] > row[3] - OCTAVE_MARGIN]


def check_capture(audition, vgm, pitch_allowance=0, loud_db=LOUD_DB):
    with open(vgm, "rb") as f:
        events = parse_vgm(f.read())
    ok = True
    name = os.path.basename(vgm)
    full_stock, clamp_stock, _ = render(audition, vgm, ["--stock"])
    _, clamp_pack, limited = render(audition, vgm, [])
    total = len(full_stock)
    print(f"{name}: clamped samples stock {clamp_stock}, pack {clamp_pack}; pack samples limited {limited}"
          f"  {'PASS' if clamp_pack <= clamp_stock else 'FAIL'}")
    ok &= clamp_pack <= clamp_stock
    pitch_total = 0
    for ch in range(3):
        stock = render(audition, vgm, ["--stock", "--channel", str(ch)])[0]
        pack = render(audition, vgm, ["--channel", str(ch)])[0]
        for side in range(2):
            label = f"AY{side} {'ABC'[ch]}"
            spans = channel_spans(events, side, ch, total)
            levels = span_levels(stock[:, side], pack[:, side], spans)
            checked, where = note_check(levels)
            missing = len(where)
            loud = loudness_db(levels)
            notes = held_notes(events, side, ch, total)
            rows = pitch_check(pack[:, side], notes)
            ctrl = pitch_check(stock[:, side], notes)
            bad, bad_ctrl = pitch_fails(rows), pitch_fails(ctrl)
            pitch_total += len(bad)
            line_ok = missing == 0 and abs(loud) <= loud_db and (pitch_allowance > 0 or not bad)
            ok &= line_ok
            print(f"  {label}: notes {len(spans)}, measured {checked}, missing {missing}; loudness {loud:+.2f} dB; "
                  f"held notes {len(rows)}, pitch fails {len(bad)} (stock control {len(bad_ctrl)})"
                  f"  {'PASS' if line_ok else 'FAIL'}")
            for k in where[:5]:
                print(f"      missing at {k / RATE:.2f} s")
            for s, f0, cents, r, rh in bad[:5]:
                print(f"      pitch at {s / RATE:.2f} s: {f0:.1f} Hz, {cents:+.1f} cents, r {r:.3f}, r(T/2) {rh:.3f}")
    if pitch_allowance > 0:
        within = pitch_total <= pitch_allowance
        ok &= within
        print(f"  pitch fails {pitch_total} against an accepted limit of {pitch_allowance}  {'PASS' if within else 'FAIL'}")
    return ok


def allowances(path, pack):
    with open(path, "rb") as f:
        limits = tomllib.load(f).get("limit", [])
    return {lim["capture"]: (lim.get("pitch_fails", 0), lim.get("loudness_db", LOUD_DB))
            for lim in limits if lim["pack"] == pack}


def main(argv):
    args = list(argv[1:])
    known, pack = None, None
    while args and args[0] in ("--known", "--pack") and len(args) > 1:
        if args[0] == "--known":
            known = args[1]
        else:
            pack = args[1]
        args = args[2:]
    if len(args) < 2 or (known is None) != (pack is None):
        print(__doc__)
        return 2
    allow = allowances(known, pack) if known else {}
    ok = True
    for vgm in args[1:]:
        ok &= check_capture(args[0], vgm, *allow.get(os.path.basename(vgm), (0, LOUD_DB)))
    print("M1:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
