import math
import struct
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools" / "samples"))
import prepare as prep  # noqa: E402

SR = 44100


def tone(f0, seconds, rate=SR, harmonics=8, vibrato_cents=0.0, swell_db=0.0):
    t = np.arange(int(seconds * rate)) / rate
    inst = f0 * 2 ** (vibrato_cents / 1200 * np.sin(2 * np.pi * 5.5 * t))
    ph = 2 * np.pi * np.cumsum(inst) / rate
    x = sum(np.sin(k * ph) / k for k in range(1, harmonics + 1))
    return x * 10 ** (swell_db / 20 * t / seconds) * 0.2


def run(*notes, gap=0.3, rate=SR):
    parts = []
    for f0, s in notes:
        parts += [np.zeros(int(gap * rate)), tone(f0, s, rate)]
    parts.append(np.zeros(int(gap * rate)))
    return np.concatenate(parts)


def ieee_extended(x):
    exp = int(math.floor(math.log2(x)))
    return struct.pack(">HQ", exp + 16383, int(x / 2 ** exp * 2 ** 63))


def aiff_bytes(x, rate=SR, bits=16, channels=1):
    pcm = (np.clip(x, -1, 1) * 32767).astype(">i2")
    if channels == 2:
        pcm = np.repeat(pcm, 2)
    comm = struct.pack(">hIh", channels, len(x), bits) + ieee_extended(rate)
    ssnd = struct.pack(">II", 0, 0) + pcm.tobytes()
    body = b"AIFF" + b"COMM" + struct.pack(">I", len(comm)) + comm + b"SSND" + struct.pack(">I", len(ssnd)) + ssnd
    return b"FORM" + struct.pack(">I", len(body)) + body


def hz(midi):
    return 440 * 2 ** ((midi - 69) / 12)


def read_smpl(path):
    data = Path(path).read_bytes()
    p, chunks = 12, {}
    while p + 8 <= len(data):
        cid, size = data[p:p + 4], struct.unpack("<I", data[p + 4:p + 8])[0]
        chunks[cid] = data[p + 8:p + 8 + size]
        p += 8 + size + (size & 1)
    smpl = chunks[b"smpl"]
    note, frac = struct.unpack("<II", smpl[12:20])
    start, end = struct.unpack("<II", smpl[36 + 8:36 + 16])
    root = 440 * 2 ** ((note + frac / 2 ** 32 - 69) / 12)
    return chunks, root, start, end


class ReadAiffTests(unittest.TestCase):
    def test_round_trip(self):
        with tempfile.TemporaryDirectory() as d:
            x = tone(440, 0.1)
            Path(d, "a.aiff").write_bytes(aiff_bytes(x))
            y, rate = prep.read_aiff(Path(d, "a.aiff"))
            self.assertEqual(rate, SR)
            self.assertLess(np.max(np.abs(y - x)), 1e-4)

    def test_stereo_is_mixed_to_mono(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, "s.aiff").write_bytes(aiff_bytes(tone(440, 0.05), channels=2))
            y, _ = prep.read_aiff(Path(d, "s.aiff"))
            self.assertEqual(len(y), int(0.05 * SR))

    def test_rejections(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, "w.aiff").write_bytes(b"RIFF\0\0\0\0WAVE")
            Path(d, "b8.aiff").write_bytes(aiff_bytes(tone(440, 0.01), bits=8))
            Path(d, "nocomm.aiff").write_bytes(b"FORM" + struct.pack(">I", 4) + b"AIFF")
            for name in ("w.aiff", "b8.aiff", "nocomm.aiff"):
                with self.subTest(name), self.assertRaises(ValueError):
                    prep.read_aiff(Path(d, name))


class SignalTests(unittest.TestCase):
    def test_resample_keeps_pitch_and_level_and_drops_the_top(self):
        t = np.arange(SR) / SR
        x = np.sin(2 * np.pi * 1000 * t) + np.sin(2 * np.pi * 15000 * t)
        y = prep.resample(x, SR, prep.RATE)
        self.assertEqual(len(y), prep.RATE)
        spec = np.abs(np.fft.rfft(y)) / (len(y) / 2)
        self.assertAlmostEqual(spec[1000], 1.0, places=2)
        self.assertLess(spec[int(0.45 * prep.RATE):].max(), 1e-6)

    def test_f0_within_a_tenth_of_a_cent(self):
        for f0 in (82.41, 261.63, 659.26):
            got = prep.f0_of(tone(f0, 0.6, prep.RATE), prep.RATE)
            self.assertLess(abs(1200 * math.log2(got / f0)), 0.1, f0)

    def test_pick_note_takes_the_nearest_note_of_the_run(self):
        x = run((hz(60), 0.8), (hz(64), 0.8), (hz(67), 0.8))
        note = prep.pick_note(x, SR, 64, "run.aiff")
        self.assertLess(abs(1200 * math.log2(prep.f0_of(note[SR // 4:SR // 2], SR) / hz(64))), 1)

    def test_pick_note_needs_a_note(self):
        with self.assertRaises(ValueError):
            prep.pick_note(np.zeros(SR), SR, 60, "silence.aiff")

    def test_pick_note_refuses_a_note_the_run_lacks(self):
        with self.assertRaises(ValueError):
            prep.pick_note(run((hz(60), 0.8), (hz(64), 0.8)), SR, 62, "run.aiff")

    def test_pick_note_is_not_fooled_by_a_weak_fundamental(self):
        t = np.arange(int(0.8 * SR)) / SR
        weak = sum(np.sin(2 * np.pi * k * hz(37) * t) * (0.05 if k == 1 else 1 / k) for k in (1, 3, 5, 7)) * 0.2
        x = np.concatenate([np.zeros(SR // 4), weak, np.zeros(SR // 4), tone(hz(46), 0.8), np.zeros(SR // 4)])
        note = prep.pick_note(x, SR, 37, "run.aiff")
        self.assertLess(len(note), int(1.0 * SR))
        self.assertGreater(np.abs(note[: SR // 2]).max(), 0)
        self.assertLess(abs(prep.f0_of(note[SR // 4:SR // 2], SR) - hz(37)), 1.5)

    def test_short_blips_are_not_notes(self):
        x = run((hz(60), 0.1), (hz(62), 0.8))
        self.assertEqual(len(prep.notes_in_run(x, SR)), 1)

    def test_trim_onset_keeps_two_ms_and_fades_them_in(self):
        sil = int(0.05 * prep.RATE)
        x = np.concatenate([np.zeros(sil), tone(hz(60), 0.5, prep.RATE)])
        y = prep.trim_onset(x, prep.RATE)
        lead = int(prep.LEAD_S * prep.RATE)
        self.assertLessEqual(abs((len(x) - len(y)) - (sil - lead)), int(0.002 * prep.RATE))
        self.assertEqual(y[0], 0.0)

    def test_root_to_midi(self):
        self.assertEqual(prep.root_to_midi(440.0), (69, 0))
        note, frac = prep.root_to_midi(hz(60.25))
        self.assertEqual(note, 60)
        self.assertAlmostEqual(frac / 2 ** 32, 0.25, places=6)

    def test_to_u8_rounds_and_clips(self):
        self.assertEqual(list(prep.to_u8(np.array([-2.0, -1.0, 0.0, 0.5, 1.0, 2.0]), 1.0)), [1, 1, 128, 192, 255, 255])


class ZoneTests(unittest.TestCase):
    def build(self, **kw):
        x = np.concatenate([np.zeros(2000), tone(hz(52), 1.4, SR, **kw)])
        return prep.build_zone(x, SR)

    def test_root_and_loop_length(self):
        samples, root, start, end = self.build()
        self.assertLess(abs(1200 * math.log2(root / hz(52))), 0.2)
        self.assertAlmostEqual((end - start) / prep.RATE, prep.LOOP_S, delta=8 / hz(52) + 0.001)
        self.assertEqual(len(samples), end)

    def test_a_swelling_vibrato_note_loops_level_and_continuous(self):
        samples, root, start, end = self.build(vibrato_cents=15, swell_db=10)
        w = int(0.05 * prep.RATE)
        before = np.sqrt(np.mean(samples[end - w:end] ** 2))
        after = np.sqrt(np.mean(samples[start:start + w] ** 2))
        self.assertLess(abs(20 * math.log10(before / after)), 1.0)
        steps = np.abs(np.diff(samples[start:end]))
        self.assertLess(abs(samples[end - 1] - samples[start]), np.percentile(steps, 99))

    def test_a_short_note_is_rejected(self):
        with self.assertRaises(ValueError):
            prep.build_zone(tone(hz(52), 0.5, SR), SR)


class PrepareTests(unittest.TestCase):
    SOURCES = """
[[zone]]
out = "a_low.wav"
source = "low.aiff"
url = "https://example.invalid/low.aiff"
note = 48
group = "a"

[[zone]]
out = "a_high.wav"
source = "high.aiff"
url = "https://example.invalid/high.aiff"
note = 72
group = "a"

[[zone]]
out = "b.wav"
source = "b.aiff"
url = "https://example.invalid/b.aiff"
note = 60
group = "b"
"""

    def test_groups_share_one_gain_and_the_wav_carries_root_and_loop(self):
        with tempfile.TemporaryDirectory() as d:
            src, out = Path(d, "src"), Path(d, "out")
            src.mkdir()
            Path(src, "low.aiff").write_bytes(aiff_bytes(run((hz(48), 1.4))))
            Path(src, "high.aiff").write_bytes(aiff_bytes(run((hz(72), 1.4)) * 0.3))
            Path(src, "b.aiff").write_bytes(aiff_bytes(run((hz(60), 1.4))))
            report = prep.prepare(tomllib.loads(self.SOURCES), src, out)
            self.assertEqual(len(report), 3)
            levels, peaks = [], []
            for name, midi in (("a_low.wav", 48), ("a_high.wav", 72)):
                chunks, root, start, end = read_smpl(out / name)
                self.assertLess(abs(1200 * math.log2(root / hz(midi))), 0.5)
                fmt = struct.unpack("<HHIIHH", chunks[b"fmt "])
                self.assertEqual(fmt, (1, 1, prep.RATE, prep.RATE, 1, 8))
                pcm = np.frombuffer(chunks[b"data"], dtype=np.uint8).astype(float) - 128
                self.assertEqual(len(pcm), end + 1)
                levels.append(np.sqrt(np.mean(pcm[start:end + 1] ** 2)))
                peaks.append(np.abs(pcm).max())
            self.assertLess(abs(20 * math.log10(levels[0] / levels[1])), 0.3)
            self.assertGreaterEqual(max(peaks), 126)

    def test_main(self):
        self.assertEqual(prep.main(["prepare.py"]), 2)
        with tempfile.TemporaryDirectory() as d:
            src = Path(d, "src")
            src.mkdir()
            Path(src, "x.aiff").write_bytes(aiff_bytes(run((hz(60), 1.4))))
            toml = Path(d, "s.toml")
            toml.write_text('[[zone]]\nout = "x.wav"\nsource = "x.aiff"\nurl = "u"\nnote = 60\ngroup = "g"\n')
            self.assertEqual(prep.main(["prepare.py", str(toml), str(src), str(Path(d, "out"))]), 0)
            self.assertTrue(Path(d, "out", "x.wav").exists())


if __name__ == "__main__":
    unittest.main()


def scooped(f0, seconds, rate, scoop_cents=40.0, settle=0.12, quiet_db=-12.0, vibrato_cents=0.0):
    t = np.arange(int(seconds * rate)) / rate
    k = np.clip(1 - t / settle, 0, 1)
    cents = scoop_cents * k + vibrato_cents * np.sin(2 * np.pi * 5.5 * t)
    ph = 2 * np.pi * np.cumsum(f0 * 2 ** (cents / 1200)) / rate
    x = sum(np.sin(h * ph) / h for h in range(1, 7)) * 0.2
    return x * 10 ** (quiet_db * k / 20)


def track_cents(x, rate, f0, a, b):
    pos, hz = prep.pitch_track(x, rate, f0)
    sel = (pos >= a * rate) & (pos < b * rate) & ~np.isnan(hz)
    return 1200 * np.log2(hz[sel] / f0)


class AttackTests(unittest.TestCase):
    R = prep.RATE

    def test_pitch_track_follows_a_glide(self):
        x = scooped(hz(52), 0.6, self.R, quiet_db=0)
        early = track_cents(x, self.R, hz(52), 0.01, 0.03)
        late = track_cents(x, self.R, hz(52), 0.3, 0.5)
        self.assertGreater(np.median(early), 25)
        self.assertLess(np.max(np.abs(late)), 2)

    def test_pitch_track_skips_silence(self):
        x = np.concatenate([np.zeros(4000), tone(hz(52), 0.3, self.R)])
        _, f = prep.pitch_track(x, self.R, hz(52))
        self.assertTrue(np.isnan(f[0]) and not np.isnan(f[-1]))
        self.assertIs(prep.flatten_pitch(np.zeros(4000), self.R, hz(52)).dtype, np.zeros(1).dtype)

    def test_flatten_pitch_removes_the_scoop_and_keeps_vibrato(self):
        x = scooped(hz(52), 0.9, self.R, quiet_db=0, vibrato_cents=15)
        y = prep.flatten_pitch(x, self.R, hz(52))
        att = track_cents(y, self.R, hz(52), 0.04, 0.12)
        self.assertLess(abs(np.median(att)), 8)
        body = track_cents(y, self.R, hz(52), 0.3, 0.8)
        self.assertGreater(np.std(body), 6)
        self.assertLess(abs(np.mean(body)), 3)

    def test_level_attack_raises_a_slow_start_but_never_lowers(self):
        x = scooped(hz(52), 0.9, self.R, scoop_cents=0)
        y = prep.level_attack(x, self.R, int(prep.LOOP_START_S * self.R))
        sus = np.sqrt(np.mean(y[int(0.3 * self.R):int(0.6 * self.R)] ** 2))
        att = np.sqrt(np.mean(y[int(0.015 * self.R):int(0.06 * self.R)] ** 2))
        self.assertGreater(20 * np.log10(att / sus), 20 * np.log10(prep.LEVEL_TARGET) - 1)
        self.assertTrue(np.all(np.abs(y) >= np.abs(x) - 1e-12))
        self.assertLessEqual(np.max(np.abs(y) / (np.abs(x) + 1e-9)), prep.ATTACK_BOOST + 1e-6)
        self.assertTrue(np.allclose(y[int(0.13 * self.R):], x[int(0.13 * self.R):]))

    def test_build_zone_evens_out_a_scooped_soft_attack(self):
        x = np.concatenate([np.zeros(2000), scooped(hz(52), 1.4, SR)])
        samples, root, start, end = prep.build_zone(x, SR)
        self.assertLess(abs(1200 * np.log2(root / hz(52))), 0.5)
        att = track_cents(samples, self.R, root, 0.04, 0.12)
        self.assertLess(abs(np.median(att)), 8)
        sus = np.sqrt(np.mean(samples[start:end] ** 2))
        early = np.sqrt(np.mean(samples[int(0.015 * self.R):int(0.06 * self.R)] ** 2))
        self.assertGreater(20 * np.log10(early / sus), 20 * np.log10(prep.LEVEL_TARGET) - 1)


class LoopStartTests(unittest.TestCase):
    def test_a_dip_just_before_the_loop_start_is_raised(self):
        R = prep.RATE
        x = tone(hz(40), 1.4, SR)
        t = np.arange(len(x)) / SR
        x = x * np.where((t > 0.10) & (t < 0.15), 10 ** (-8 / 20), 1.0)
        samples, root, start, end = prep.build_zone(np.concatenate([np.zeros(2000), x]), SR)
        sus = np.sqrt(np.mean(samples[start:end] ** 2))
        for a in np.arange(0.02, start / R - 0.02, 0.02):
            seg = samples[int(a * R):int((a + 0.02) * R)]
            self.assertGreater(20 * np.log10(np.sqrt(np.mean(seg ** 2)) / sus), 20 * np.log10(prep.LEVEL_TARGET) - 1, f"{a:.2f} s")


def wav_bytes(x, rate=SR, bits=16, channels=1, fmt=1):
    if bits == 16:
        pcm = (np.clip(x, -1, 1) * 32767).astype("<i2")
        if channels == 2:
            pcm = np.repeat(pcm, 2)
        data = pcm.tobytes()
    else:
        v = (np.clip(x, -1, 1) * (2 ** 23 - 1)).astype(np.int32) & 0xFFFFFF
        data = np.stack([v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF], 1).astype(np.uint8).tobytes()
    f = struct.pack("<HHIIHH", fmt, channels, rate, rate * channels * bits // 8, channels * bits // 8, bits)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(f)) + f + b"data" + struct.pack("<I", len(data)) + data
    return b"RIFF" + struct.pack("<I", len(body)) + body


def weak_fundamental(f0, seconds, rate):
    t = np.arange(int(seconds * rate)) / rate
    return sum(np.sin(2 * np.pi * k * f0 * t) * (0.05 if k % 2 else 1) / k for k in range(1, 11)) * 0.2


class WavSourceTests(unittest.TestCase):
    def test_reads_16_bit_stereo_and_24_bit_mono(self):
        x = tone(440, 0.05)
        with tempfile.TemporaryDirectory() as d:
            Path(d, "s.wav").write_bytes(wav_bytes(x, channels=2))
            Path(d, "m.wav").write_bytes(wav_bytes(x, bits=24))
            for name, tol in (("s.wav", 1e-4), ("m.wav", 1e-6)):
                y, rate = prep.read_source(Path(d, name))
                self.assertEqual(rate, SR)
                self.assertLess(np.max(np.abs(y - x)), tol, name)
            Path(d, "a.aiff").write_bytes(aiff_bytes(x))
            self.assertEqual(len(prep.read_source(Path(d, "a.aiff"))[0]), len(x))

    def test_wav_rejections(self):
        x = tone(440, 0.01)
        with tempfile.TemporaryDirectory() as d:
            Path(d, "f.wav").write_bytes(wav_bytes(x, fmt=3))
            Path(d, "b8.wav").write_bytes(wav_bytes(x).replace(struct.pack("<H", 16), struct.pack("<H", 8), 1))
            Path(d, "x.wav").write_bytes(b"FORM\0\0\0\0AIFF")
            Path(d, "nofmt.wav").write_bytes(b"RIFF" + struct.pack("<I", 4) + b"WAVE")
            for name in ("f.wav", "x.wav", "nofmt.wav"):
                with self.subTest(name), self.assertRaises(ValueError):
                    prep.read_wav(Path(d, name))

    def test_a_real_match_outranks_an_octave_match(self):
        self.assertLess(prep.octave_distance(hz(40.4), 40), prep.octave_distance(hz(52.0), 40))
        self.assertAlmostEqual(prep.octave_distance(hz(48.1), 36), 1.1, places=5)
        self.assertGreater(prep.octave_distance(hz(43), 36), 1.5)

    def test_a_note_reading_an_octave_high_is_still_picked(self):
        x = np.concatenate([np.zeros(SR // 4), weak_fundamental(hz(36), 1.4, SR), np.zeros(SR // 4)])
        note = prep.pick_note(x, SR, 36, "pedal.wav")
        self.assertGreater(len(note), SR)

    def test_build_zone_takes_the_octave_from_the_requested_note(self):
        x = np.concatenate([np.zeros(2000), weak_fundamental(hz(36), 1.4, SR)])
        _, wide, _, _ = prep.build_zone(x, SR)
        _, root, _, _ = prep.build_zone(x, SR, 36)
        self.assertGreater(abs(1200 * np.log2(wide / hz(36))), 600)
        self.assertLess(abs(1200 * np.log2(root / hz(36))), 1)


class GroupSettingTests(unittest.TestCase):
    def test_a_group_onset_share_starts_its_zones_later(self):
        sil = int(0.05 * prep.RATE)
        x = np.concatenate([np.zeros(sil), scooped(hz(60), 0.5, prep.RATE, scoop_cents=0, quiet_db=-20)])
        early, late = prep.trim_onset(x, prep.RATE), prep.trim_onset(x, prep.RATE, 0.5)
        self.assertGreater(len(early) - len(late), int(0.01 * prep.RATE))

    def test_prepare_reads_group_settings(self):
        src = tomllib.loads(PrepareTests.SOURCES + '\n[group.a]\nonset_share = 0.5\n')
        with tempfile.TemporaryDirectory() as d:
            s, o1, o2 = Path(d, "src"), Path(d, "o1"), Path(d, "o2")
            s.mkdir()
            for name, midi in (("low.aiff", 48), ("high.aiff", 72), ("b.aiff", 60)):
                t = np.arange(int(1.4 * SR)) / SR
                note = tone(hz(midi), 1.4) * np.clip(t / 0.08, 0.05, 1)
                Path(s, name).write_bytes(aiff_bytes(np.concatenate([np.zeros(SR // 4), note, np.zeros(SR // 4)])))
            prep.prepare(src, s, o1)
            plain = tomllib.loads(PrepareTests.SOURCES)
            prep.prepare(plain, s, o2)
            self.assertNotEqual(Path(o1, "a_low.wav").read_bytes(), Path(o2, "a_low.wav").read_bytes())
            self.assertEqual(Path(o1, "b.wav").read_bytes(), Path(o2, "b.wav").read_bytes())


def swirling(f0, seconds, rate=SR, harmonics=8, depth_db=20.0):
    t = np.arange(int(seconds * rate)) / rate
    x = np.zeros(len(t))
    for k in range(1, harmonics + 1):
        swing = 10 ** (depth_db / 40 * np.sin(2 * np.pi * (1.3 + 0.7 * k) * t + k))
        x += swing * np.sin(2 * np.pi * k * f0 * t) / k
    return x * 0.1


class SteadyLoopTests(unittest.TestCase):
    def harmonic_db(self, x, f0, a, b):
        w = int(0.08 * prep.RATE)
        rows = []
        for i in range(a, b - w, w // 2):
            seg = x[i:i + w] * np.hanning(w)
            n = np.arange(w)
            rows.append([abs(np.dot(seg, np.exp(-2j * np.pi * k * f0 * n / prep.RATE))) for k in (1, 2, 3)])
        return 20 * np.log10(np.array(rows))

    def test_harmonic_levels_reads_known_amplitudes(self):
        rate = prep.RATE
        t = np.arange(rate) / rate
        x = 0.5 * np.sin(2 * np.pi * 200 * t) + 0.25 * np.sin(2 * np.pi * 400 * t + 1)
        levels = prep.harmonic_levels(x, rate, 200.0, 0, len(x))
        self.assertAlmostEqual(levels[0], 0.5, delta=0.005)
        self.assertAlmostEqual(levels[1], 0.25, delta=0.005)
        self.assertLess(levels[2], 0.005)
        self.assertEqual(len(levels), int(0.45 * rate / 200))

    def test_loop_length_holds_whole_periods_at_the_pitch(self):
        for f0 in (92.49, 155.58, 311.06, 621.39, 1000.0):
            n, periods = prep.loop_period_count(prep.RATE, f0)
            lo, hi = (int(s * prep.RATE) for s in prep.STEADY_LEN_S)
            self.assertTrue(lo <= n <= hi)
            self.assertLess(abs(1200 * math.log2(periods * prep.RATE / n / f0)), 0.5)

    def test_a_swirling_note_gets_a_steady_seamless_loop(self):
        f0 = hz(51)
        x = prep.resample(swirling(f0, 3.0), SR, prep.RATE)
        start = int(prep.LOOP_START_S * prep.RATE)
        out, f, s, e = prep.steady_loop(x, prep.RATE, f0, start)
        self.assertEqual((s, len(out)), (start, e))
        self.assertLess(abs(1200 * math.log2(f / f0)), 0.5)
        fade = int(prep.STEADY_XFADE_S * prep.RATE)
        self.assertTrue(np.array_equal(out[:start - fade], x[:start - fade]))
        played = np.concatenate([out[:e]] + [out[s:e]] * 20)
        swing = self.harmonic_db(played, f, e, len(played))
        self.assertLess((swing.max(0) - swing.min(0)).max(), 0.1)
        source = self.harmonic_db(x, f0, start, len(x))
        self.assertGreater((source.max(0) - source.min(0)).max(), 10)
        body = x[start:start + int(prep.LOOP_S * prep.RATE)]
        self.assertAlmostEqual(np.sqrt(np.mean(out[s:e] ** 2)), np.sqrt(np.mean(body ** 2)), delta=1e-9)
        steps = np.abs(np.diff(out[s:e]))
        self.assertLess(abs(out[e - 1] + (out[s] - out[s + 1]) - out[s]), np.percentile(steps, 99))
        self.assertLess(abs(out[s] - 2 * out[e - 1] + out[e - 2]), 2 * np.percentile(steps, 99))

    def test_build_zone_with_steady_keeps_the_attack_and_the_pitch(self):
        x = np.concatenate([np.zeros(2000), swirling(hz(51), 3.0)])
        samples, root, start, end = prep.build_zone(x, SR, steady=True)
        self.assertLess(abs(1200 * math.log2(root / hz(51))), 0.5)
        self.assertEqual(start, int(prep.LOOP_START_S * prep.RATE))
        self.assertEqual(len(samples), end)
        fade = int(prep.STEADY_XFADE_S * prep.RATE)
        attack = np.sqrt(np.mean(samples[int(0.01 * prep.RATE):start - fade] ** 2))
        self.assertGreater(attack, 0.3 * np.sqrt(np.mean(samples[start:end] ** 2)))

    def test_prepare_reads_steady_loop(self):
        src = tomllib.loads(PrepareTests.SOURCES + '\n[group.a]\nsteady_loop = true\n')
        with tempfile.TemporaryDirectory() as d:
            s, o1, o2 = Path(d, "src"), Path(d, "o1"), Path(d, "o2")
            s.mkdir()
            for name, midi in (("low.aiff", 48), ("high.aiff", 72), ("b.aiff", 60)):
                note = swirling(hz(midi), 2.0)
                Path(s, name).write_bytes(aiff_bytes(np.concatenate([np.zeros(SR // 4), note, np.zeros(SR // 4)])))
            prep.prepare(src, s, o1)
            prep.prepare(tomllib.loads(PrepareTests.SOURCES), s, o2)
            lo, hi = (int(s * prep.RATE) for s in prep.STEADY_LEN_S)
            for name in ("a_low.wav", "a_high.wav"):
                _, _, start, end = read_smpl(Path(o1, name))
                self.assertTrue(lo <= end + 1 - start <= hi)
                self.assertEqual(start, int(prep.LOOP_START_S * prep.RATE))
            self.assertEqual(Path(o1, "b.wav").read_bytes(), Path(o2, "b.wav").read_bytes())
