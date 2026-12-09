import contextlib
import io
import os
import stat
import struct
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compat  # noqa: E402

NOTES = [(145, 0.4), (230, 0.4)]

FAKE_AUDITION = '''#!/usr/bin/env python3
import os, sys, wave
import numpy as np
mode = os.environ["FAKE_MODE"]
args = sys.argv[1:]
stock = "--stock" in args
channel = int(args[args.index("--channel") + 1]) if "--channel" in args else None
out = args[-1]
rate, clk = 50000, 1020484
sig = []
for i, (tp, secs) in enumerate(%r):
    n = int(secs * rate)
    f = clk / (16 * tp)
    if not stock and i == 1:
        if mode == "detuned":
            f *= 2 ** (40 / 1200)
        if mode == "octave":
            f *= 2
    phase = (np.arange(n) * f / rate) %% 1.0
    sq = np.where(phase < 0.5, 1.0, -1.0)
    if stock:
        sig.append(64 + 64 * sq)
    elif mode == "dropped" and i == 1:
        sig.append(np.full(n, 512.0))
    elif mode == "quiet":
        sig.append(512 + 64 * 10 ** (-3.5 / 20) * sq)
    else:
        sig.append(512 + 64 * sq)
x = np.concatenate(sig)
if channel not in (None, 0):
    x = np.full(len(x), 0.0 if stock else 512.0)
pcm = np.stack([x, np.full(len(x), 0.0)], 1).astype(np.int16)
w = wave.open(out, "wb")
w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate)
w.writeframes(pcm.tobytes())
w.close()
clamped = 5 if (mode == "clipped" and not stock and channel is None) else 0
print(f"wrote {out}: {len(x) / rate:.1f} s, clamped {clamped}, limited 0")
''' % (NOTES,)


def make_vgm():
    body = b""
    for tp, secs in NOTES:
        body += bytes([0xA0, 0, tp & 0xFF, 0xA0, 1, tp >> 8, 0xA0, 7, 0x3E, 0xA0, 8, 15])
        n = int(secs * 44100)
        while n:
            w = min(n, 65535)
            body += b"\x61" + struct.pack("<H", w)
            n -= w
    body += b"\x66"
    h = bytearray(0x100)
    h[0:4] = b"Vgm "
    h[4:8] = struct.pack("<I", 0x100 - 4 + len(body))
    h[8:12] = struct.pack("<I", 0x171)
    h[0x34:0x38] = struct.pack("<I", 0x100 - 0x34)
    h[0x74:0x78] = struct.pack("<I", 1020484 | 0x40000000)
    return bytes(h) + body


class CompatTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.audition = os.path.join(cls.dir.name, "audition")
        with open(cls.audition, "w") as f:
            f.write(FAKE_AUDITION.replace("#!/usr/bin/env python3", "#!" + sys.executable))
        os.chmod(cls.audition, os.stat(cls.audition).st_mode | stat.S_IEXEC)
        cls.vgm = os.path.join(cls.dir.name, "two_notes.vgm")
        with open(cls.vgm, "wb") as f:
            f.write(make_vgm())

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def check(self, mode):
        os.environ["FAKE_MODE"] = mode
        with contextlib.redirect_stdout(io.StringIO()) as out:
            ok = compat.check_capture(self.audition, self.vgm)
        return ok, out.getvalue()

    def test_faithful_render_passes(self):
        ok, report = self.check("faithful")
        self.assertTrue(ok, report)

    def test_dropped_note_fails(self):
        ok, report = self.check("dropped")
        self.assertFalse(ok)
        self.assertIn("missing 1", report)

    def test_detuned_note_fails(self):
        ok, report = self.check("detuned")
        self.assertFalse(ok)
        self.assertIn("pitch fails 1", report)

    def test_octave_error_fails(self):
        ok, report = self.check("octave")
        self.assertFalse(ok)
        self.assertIn("pitch fails 1", report)

    def check_allowed(self, mode, allowance):
        os.environ["FAKE_MODE"] = mode
        with contextlib.redirect_stdout(io.StringIO()) as out:
            ok = compat.check_capture(self.audition, self.vgm, allowance)
        return ok, out.getvalue()

    def test_an_accepted_pitch_limit_passes_up_to_its_count(self):
        ok, report = self.check_allowed("detuned", 1)
        self.assertTrue(ok, report)
        self.assertIn("pitch fails 1 against an accepted limit of 1  PASS", report)
        ok, report = self.check_allowed("faithful", 1)
        self.assertTrue(ok, report)

    def test_an_accepted_pitch_limit_does_not_excuse_more(self):
        ok, report = self.check_allowed("octave", 1)
        self.assertTrue(ok, report)
        os.environ["FAKE_MODE"] = "detuned"
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertFalse(compat.check_capture(self.audition, self.vgm, 0))

    def test_an_accepted_pitch_limit_never_excuses_a_missing_note(self):
        ok, report = self.check_allowed("dropped", 5)
        self.assertFalse(ok)
        self.assertIn("missing 1", report)

    def test_main_reads_limits_for_the_named_pack(self):
        limits = os.path.join(self.dir.name, "known.toml")
        with open(limits, "w") as f:
            f.write('[[limit]]\npack = "brass"\ncapture = "two_notes.vgm"\npitch_fails = 1\nreason = "x"\n'
                    '[[limit]]\npack = "other"\ncapture = "two_notes.vgm"\npitch_fails = 9\nreason = "x"\n')
        self.assertEqual(compat.allowances(limits, "brass"), {"two_notes.vgm": (1, compat.LOUD_DB)})
        self.assertEqual(compat.allowances(limits, "none"), {})
        os.environ["FAKE_MODE"] = "detuned"
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(compat.main(["c", "--known", limits, "--pack", "brass", self.audition, self.vgm]), 0)
            self.assertEqual(compat.main(["c", "--known", limits, "--pack", "none", self.audition, self.vgm]), 1)
            self.assertEqual(compat.main(["c", self.audition, self.vgm]), 1)
            self.assertEqual(compat.main(["c", "--known", limits, self.audition, self.vgm]), 2)
            self.assertEqual(compat.main(["c", self.audition]), 2)

    def test_an_accepted_loudness_limit_widens_only_loudness(self):
        os.environ["FAKE_MODE"] = "quiet"
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertFalse(compat.check_capture(self.audition, self.vgm))
            self.assertTrue(compat.check_capture(self.audition, self.vgm, 0, 4.0))
        limits = os.path.join(self.dir.name, "loud.toml")
        with open(limits, "w") as f:
            f.write('[[limit]]\npack = "w"\ncapture = "two_notes.vgm"\nloudness_db = 4.0\nreason = "x"\n')
        self.assertEqual(compat.allowances(limits, "w"), {"two_notes.vgm": (0, 4.0)})
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(compat.main(["c", "--known", limits, "--pack", "w", self.audition, self.vgm]), 0)
        os.environ["FAKE_MODE"] = "dropped"
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertFalse(compat.check_capture(self.audition, self.vgm, 0, 40.0))

    def test_clipping_fails(self):
        ok, report = self.check("clipped")
        self.assertFalse(ok)
        self.assertIn("pack 5", report)

    def test_vgm_parse_and_spans(self):
        events = compat.parse_vgm(make_vgm())
        self.assertEqual(len(events), 8)
        spans = compat.channel_spans(events, 0, 0, 40000)
        self.assertEqual([(tp, rv) for _, _, tp, rv in spans], [(145, True), (230, True)])
        self.assertEqual(compat.held_notes(events, 0, 0, 40000)[1][2], 230)
        self.assertEqual(compat.channel_spans(events, 1, 0, 40000), [])

    def test_level_step_does_not_count_as_sound(self):
        n, tp = 20000, 145
        phase = (np.arange(n) * compat.AY_CLOCK / (16 * tp) / compat.RATE) % 1.0
        sq = np.where(phase < 0.5, 1.0, 0.0)
        steady = 100 * sq
        stepped = np.concatenate([100 * sq[:n // 2], 300 + 100 * sq[n // 2:]])
        naive = np.sqrt(((stepped - stepped.mean()) ** 2).mean())
        self.assertGreater(naive, 3 * compat.tone_rms(steady, tp))
        ratio_db = 20 * np.log10(compat.tone_rms(stepped, tp) / compat.tone_rms(steady, tp))
        self.assertLess(abs(ratio_db), 0.5)

    def test_loudness(self):
        rows = [(10.0, 10 * 10 ** (2 / 20), 1000, 0), (20.0, 20 * 10 ** (2 / 20), 1000, 0)]
        self.assertAlmostEqual(compat.loudness_db(rows), 2.0, places=6)
        self.assertEqual(compat.loudness_db([]), 0.0)

    def test_quiet_notes_below_the_floor_are_not_judged(self):
        rows = [(100.0, 100.0, 1000, 0), (1.0, 0.0, 1000, 50000)]
        self.assertEqual(compat.note_check(rows), (1, []))


if __name__ == "__main__":
    unittest.main()
