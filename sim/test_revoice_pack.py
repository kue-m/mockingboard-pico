import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "firmware", "cmake"))
import mb_revoice_pack as gen  # noqa: E402

VALID = """
ladder_unit = 11
lpf_hz = 9000

[voices]
ay0_a = "lead"
ay0_b = "lead"
ay0_c = "bass"
ay1_a = "lead"
ay1_b = "lead"
ay1_c = "bass"

[patch.lead]
algorithm = 4
feedback = 4
brightness = 0.5
op = [ { mul = 1, tl = 30 }, { mul = 1, tl = 0 }, { mul = 1, tl = 36 }, { mul = 1, tl = 6 } ]

[patch.bass]
algorithm = 0
feedback = 5
brightness = 0
op = [ { mul = 1, tl = 40 }, { mul = 2, tl = 34 }, { mul = 1, tl = 30 }, { mul = 1, tl = 0 } ]
"""


def variant(old, new):
    assert old in VALID, old
    return VALID.replace(old, new, 1)


class ParseTests(unittest.TestCase):
    def test_valid_pack(self):
        pack = gen.parse(VALID)
        self.assertEqual(pack["names"], ["lead", "bass"])
        self.assertEqual(pack["voice_patch"], [0, 0, 1, 0, 0, 1])
        self.assertEqual(pack["patches"][0]["level"][1], 32767)
        self.assertEqual(pack["patches"][0]["brightness"], 16384)
        self.assertEqual(pack["ladder_unit"], 11)

    def test_tl_is_0_75_db_per_step(self):
        self.assertEqual(gen.tl_to_level(0), 32767)
        self.assertEqual(gen.tl_to_level(8), round(32767 * 10 ** (-6 / 20)))
        self.assertEqual(gen.tl_to_level(127), 0)

    def test_cutoff_alpha(self):
        self.assertEqual(gen.cutoff_to_alpha(0), 0)
        a = gen.cutoff_to_alpha(9000)
        self.assertTrue(20000 < a < 24000)

    def test_rejections(self):
        bad = {
            "algorithm out of range": variant("algorithm = 4", "algorithm = 8"),
            "algorithm missing": variant("algorithm = 4\n", ""),
            "feedback out of range": variant("feedback = 4", "feedback = 9"),
            "mul zero": variant("{ mul = 1, tl = 30 }", "{ mul = 0, tl = 30 }"),
            "tl out of range": variant("{ mul = 1, tl = 30 }", "{ mul = 1, tl = 128 }"),
            "tl not integer": variant("{ mul = 1, tl = 30 }", "{ mul = 1, tl = 3.5 }"),
            "brightness out of range": variant("brightness = 0.5", "brightness = 1.5"),
            "brightness missing": variant("brightness = 0.5\n", ""),
            "unknown voice patch": variant('ay0_a = "lead"', 'ay0_a = "organ"'),
            "missing voice": variant('ay1_c = "bass"\n', ""),
            "three operators": variant(", { mul = 1, tl = 6 } ]", " ]"),
            "ladder out of range": variant("ladder_unit = 11", "ladder_unit = 99"),
            "cutoff above Nyquist": variant("lpf_hz = 9000", "lpf_hz = 30000"),
            "shared multiple": variant(
                "op = [ { mul = 1, tl = 30 }, { mul = 1, tl = 0 }, { mul = 1, tl = 36 }, { mul = 1, tl = 6 } ]",
                "op = [ { mul = 2, tl = 30 }, { mul = 2, tl = 0 }, { mul = 4, tl = 36 }, { mul = 2, tl = 6 } ]"),
            "all silent": variant(
                "op = [ { mul = 1, tl = 30 }, { mul = 1, tl = 0 }, { mul = 1, tl = 36 }, { mul = 1, tl = 6 } ]",
                "op = [ { mul = 1, tl = 127 }, { mul = 1, tl = 127 }, { mul = 1, tl = 127 }, { mul = 1, tl = 127 } ]"),
        }
        for label, text in bad.items():
            with self.subTest(label):
                with self.assertRaises(gen.PackError):
                    gen.parse(text)

    def test_silent_operator_ignored_for_pitch(self):
        text = variant(
            "op = [ { mul = 1, tl = 30 }, { mul = 1, tl = 0 }, { mul = 1, tl = 36 }, { mul = 1, tl = 6 } ]",
            "op = [ { mul = 2, tl = 127 }, { mul = 1, tl = 0 }, { mul = 1, tl = 36 }, { mul = 1, tl = 6 } ]")
        self.assertEqual(gen.parse(text)["patches"][0]["mul"][0], 2)

    def test_no_patches(self):
        with self.assertRaises(gen.PackError):
            gen.parse("ladder_unit = 0\nlpf_hz = 0\n[voices]\n")

    def test_no_voices(self):
        with self.assertRaises(gen.PackError):
            gen.parse(VALID.replace("[voices]", "[voicez]"))


WAVE = """
[patch.square]
type = "wave"
shape = "pulse"
duty = 0.125

[patch.tri]
type = "wave"
shape = "2a03_triangle"
"""

PWM = WAVE.replace("duty = 0.125\n", "duty_min = 0.1\nduty_max = 0.5\npwm_hz = 0.75\n")


class WaveTests(unittest.TestCase):
    def wave_pack(self, extra=WAVE):
        return gen.parse(VALID.replace('ay0_a = "lead"', 'ay0_a = "square"').replace('ay0_c = "bass"', 'ay0_c = "tri"') + extra)

    def test_wave_patches(self):
        pack = self.wave_pack()
        square = pack["patches"][pack["names"].index("square")]
        tri = pack["patches"][pack["names"].index("tri")]
        self.assertEqual((square["type"], square["shape"], square["duty"]), (1, 0, 8192))
        self.assertEqual((tri["type"], tri["shape"], tri["duty"]), (1, 3, 0))
        self.assertEqual(pack["voice_patch"][0], pack["names"].index("square"))

    def test_fm_is_the_default_type(self):
        lead = gen.parse(VALID)["patches"][0]
        self.assertEqual((lead["type"], lead["shape"], lead["duty"]), (0, 0, 0))
        explicit = gen.parse(variant("[patch.lead]\n", '[patch.lead]\ntype = "fm"\n'))["patches"][0]
        self.assertEqual(explicit, lead)

    def test_every_shape(self):
        for k, shape in enumerate(gen.SHAPES):
            duty = "duty = 0.5\n" if shape == "pulse" else ""
            p = gen.parse(VALID + f'[patch.w]\ntype = "wave"\nshape = "{shape}"\n{duty}')["patches"][-1]
            self.assertEqual(p["shape"], k)

    def test_duty_range(self):
        self.assertEqual(self.wave_pack(WAVE.replace("0.125", "0.95"))["patches"][2]["duty"], 62259)
        self.assertEqual(self.wave_pack(WAVE.replace("0.125", "0.05"))["patches"][2]["duty"], 3277)

    def test_wave_header_line(self):
        h = gen.render([self.wave_pack()], ["w.toml"])
        self.assertIn("{ 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, 1, 0, 8192, 0.0f, 0, 0.0f, 0, 0 },  /* square */", h)
        self.assertIn("{ 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, 1, 3, 0, 0.0f, 0, 0.0f, 0, 0 },  /* tri */", h)

    def test_pwm_sweep(self):
        p = self.wave_pack(PWM)["patches"][2]
        self.assertEqual((p["duty"], p["duty_span"], p["pwm_hz"]), (6554, 26214, 0.75))
        h = gen.render([self.wave_pack(PWM)], ["w.toml"])
        self.assertIn("{ 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, 1, 0, 6554, 0.0f, 26214, 0.75f, 0, 0 },  /* square */", h)
        edges = self.wave_pack(PWM.replace("0.1\n", "0.05\n").replace("0.5\n", "0.95\n").replace("0.75", "20"))["patches"][2]
        self.assertEqual((edges["duty"], edges["duty_span"], edges["pwm_hz"]), (3277, 58982, 20.0))
        self.assertEqual(self.wave_pack(PWM.replace("0.75", "0.05"))["patches"][2]["pwm_hz"], 0.05)

    def test_pwm_rejections(self):
        bad = {
            "duty and a sweep": PWM.replace("pwm_hz", "duty = 0.25\npwm_hz"),
            "sweep without pwm_hz": PWM.replace("pwm_hz = 0.75\n", ""),
            "sweep without duty_max": PWM.replace("duty_max = 0.5\n", ""),
            "sweep without duty_min": PWM.replace("duty_min = 0.1\n", ""),
            "min equals max": PWM.replace("duty_max = 0.5", "duty_max = 0.1"),
            "min above max": PWM.replace("duty_min = 0.1", "duty_min = 0.6"),
            "min too small": PWM.replace("duty_min = 0.1", "duty_min = 0.04"),
            "max too large": PWM.replace("duty_max = 0.5", "duty_max = 0.96"),
            "rate too slow": PWM.replace("0.75", "0.04"),
            "rate too fast": PWM.replace("0.75", "21"),
            "sweep on a triangle": WAVE + "pwm_hz = 1\n",
        }
        for label, extra in bad.items():
            with self.subTest(label):
                with self.assertRaises(gen.PackError):
                    self.wave_pack(extra)

    def test_rejections(self):
        bad = {
            "unknown type": WAVE.replace('type = "wave"', 'type = "chip"', 1),
            "unknown shape": WAVE.replace('shape = "pulse"', 'shape = "sine"'),
            "pulse without duty": WAVE.replace("duty = 0.125\n", ""),
            "duty too small": WAVE.replace("0.125", "0.04"),
            "duty too large": WAVE.replace("0.125", "0.96"),
            "duty on a triangle": WAVE + "duty = 0.5\n",
            "FM key on a wave patch": WAVE.replace("duty = 0.125", "duty = 0.125\nalgorithm = 4"),
            "misspelled key": WAVE.replace("duty = 0.125", "dutty = 0.125"),
        }
        for label, extra in bad.items():
            with self.subTest(label):
                with self.assertRaises(gen.PackError):
                    self.wave_pack(extra)

    def test_wave_key_on_fm_patch_rejected(self):
        for key in ('shape = "pulse"', "duty = 0.5", "pwm_hz = 1", "brightnes = 0.5"):
            with self.subTest(key):
                with self.assertRaises(gen.PackError):
                    gen.parse(variant("[patch.lead]\n", f"[patch.lead]\n{key}\n"))


class FilterTests(unittest.TestCase):
    def test_no_filter_by_default(self):
        self.assertEqual(gen.parse(VALID)["patches"][0]["cutoff"], 0.0)

    def test_filter_on_wave_and_fm(self):
        w = gen.parse(VALID + '[patch.w]\ntype = "wave"\nshape = "saw"\ncutoff = 2.5\n')["patches"][-1]
        self.assertEqual(w["cutoff"], 2.5)
        fm = gen.parse(variant("[patch.lead]\n", "[patch.lead]\ncutoff = 4\n"))["patches"][0]
        self.assertEqual(fm["cutoff"], 4.0)

    def test_filter_rejections(self):
        base = '[patch.w]\ntype = "wave"\nshape = "saw"\n'
        for label, extra in {"cutoff too low": "cutoff = 0.4\n", "cutoff too high": "cutoff = 33\n",
                             "resonance is not a key": "cutoff = 2\nresonance = 0.5\n"}.items():
            with self.subTest(label):
                with self.assertRaises(gen.PackError):
                    gen.parse(VALID + base + extra)

    def test_header_floats(self):
        h = gen.render([gen.parse(VALID + '[patch.w]\ntype = "wave"\nshape = "saw"\ncutoff = 2\n', "f")], ["f.toml"])
        self.assertIn("0, 1, 1, 0, 2.0f, 0, 0.0f, 0, 0 },  /* w */", h)
        self.assertEqual(gen.c_float(3), "3.0f")
        self.assertEqual(gen.c_float(1e-7), "1e-07f")


class NameTests(unittest.TestCase):
    def test_default_is_file_name(self):
        self.assertEqual(gen.parse(VALID, "ym2612")["name"], "YM2612")

    def test_name_key_wins(self):
        self.assertEqual(gen.parse('name = "Soft Brass"\n' + VALID, "x")["name"], "SOFT BRASS")

    def test_rejected_names(self):
        for bad in ('""', '"' + "A" * 17 + '"', '"caf\u00e9"', '"tab\there"', "3", '"mockingboard c"'):
            with self.subTest(bad):
                with self.assertRaises(gen.PackError):
                    gen.parse(f"name = {bad}\n" + VALID, "x")

    def test_sixteen_characters_fit(self):
        self.assertEqual(gen.parse('name = "' + "b" * 16 + '"\n' + VALID, "x")["name"], "B" * 16)


class RenderTests(unittest.TestCase):
    def test_header(self):
        h = gen.render([gen.parse(VALID, "test")], ["test.toml"])
        self.assertIn("#define MB_REVOICE_PACK_COUNT 1", h)
        self.assertIn("static const revoice_pack MB_REVOICE_PACKS[MB_REVOICE_PACK_COUNT]", h)
        self.assertIn("{ 4, 4, { 1, 1, 1, 1 }, { 2457, 32767, 1464, 19518 }, 16384, 0, 0, 0, 0.0f, 0, 0.0f, 0, 0 },  /* lead */", h)
        self.assertIn("{ MB_REVOICE_PATCHES_0, 2, { 0, 0, 1, 0, 0, 1 }, 11, 22193 },  /* TEST */", h)
        self.assertIn('    "TEST",', h)

    def test_several_packs(self):
        packs = [gen.parse(VALID, "one"), gen.parse(VALID.replace("ladder_unit = 11", "ladder_unit = 3"), "two")]
        h = gen.render(packs, ["one.toml", "two.toml"])
        self.assertIn("#define MB_REVOICE_PACK_COUNT 2", h)
        self.assertIn("MB_REVOICE_PATCHES_1[]", h)
        self.assertIn("{ MB_REVOICE_PATCHES_1, 2, { 0, 0, 1, 0, 0, 1 }, 3, 22193 },  /* TWO */", h)
        self.assertLess(h.index('"ONE"'), h.index('"TWO"'))

    def test_voice_count_and_duplicates(self):
        one = gen.parse(VALID, "one")
        for bad in ([], [None], [None, None, one], [one, gen.parse(VALID, "one")]):
            with self.subTest(len(bad)):
                with self.assertRaises(gen.PackError):
                    gen.render(bad, ["x"] * len(bad))
        many = [gen.parse(VALID, f"p{i}") for i in range(gen.MAX_VOICES)]
        gen.render(many, ["x"] * gen.MAX_VOICES)
        with self.assertRaises(gen.PackError):
            gen.render(many + [None], ["x"] * (gen.MAX_VOICES + 1))
        gen.render(many[:-1] + [None], ["x"] * gen.MAX_VOICES)

    def test_voice_table_follows_the_order(self):
        one, two = gen.parse(VALID, "one"), gen.parse(VALID, "two")
        h = gen.render([None, one, two], ["MB", "one.toml", "two.toml"])
        self.assertIn("#define MB_REVOICE_PACK_COUNT 2", h)
        self.assertIn("#define MB_VOICE_COUNT 3", h)
        self.assertIn("static const int8_t MB_VOICE_PACK[MB_VOICE_COUNT] = { -1, 0, 1 };", h)
        self.assertLess(h.index('"MOCKINGBOARD C"'), h.index('"ONE"'))
        h2 = gen.render([one, None], ["one.toml", "MB"])
        self.assertIn("MB_VOICE_PACK[MB_VOICE_COUNT] = { 0, -1 };", h2)
        self.assertLess(h2.index('"ONE"'), h2.index('"MOCKINGBOARD C"'))
        self.assertIn(f"#define MB_VOICE_LIST_ID 0x{gen.list_id(['ONE', 'MOCKINGBOARD C']):08X}u", h2)

    def test_list_id(self):
        self.assertEqual(gen.list_id([""]), 0x811C9DC5)
        self.assertEqual(gen.list_id(["a"]), 0xE40C292C)
        self.assertNotEqual(gen.list_id(["MOCKINGBOARD C", "YM2612"]), gen.list_id(["YM2612", "MOCKINGBOARD C"]))
        self.assertNotEqual(gen.list_id(["AB", "C"]), gen.list_id(["A", "BC"]))

    def test_main(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "p.toml")
            out = os.path.join(d, "p.h")
            with open(src, "w") as f:
                f.write(VALID)
            self.assertEqual(gen.main(["x", src, out]), 0)
            self.assertTrue(os.path.getsize(out) > 0)
            src2 = os.path.join(d, "q.toml")
            with open(src2, "w") as f:
                f.write(VALID)
            self.assertEqual(gen.main(["x", src, src2, out]), 0)
            with open(out) as f:
                self.assertIn('"Q",', f.read())
            self.assertEqual(gen.main(["x", src, src, out]), 1)
            self.assertEqual(gen.main(["x", src2, "MB", out]), 0)
            with open(out) as f:
                text = f.read()
            self.assertLess(text.index('"Q",'), text.index('"MOCKINGBOARD C",'))
            self.assertEqual(gen.main(["x", "MB", out]), 1)
            with open(src, "w") as f:
                f.write(variant("algorithm = 4", "algorithm = 8"))
            self.assertEqual(gen.main(["x", src, out]), 1)
            with open(src, "w") as f:
                f.write("not = [toml")
            self.assertEqual(gen.main(["x", src, out]), 1)
            self.assertEqual(gen.main(["x"]), 2)

    def test_shipped_packs_are_valid(self):
        packs = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "firmware", "packs")
        for name in sorted(os.listdir(packs)):
            if name.endswith(".toml"):
                with self.subTest(name):
                    with open(os.path.join(packs, name), "rb") as f:
                        gen.parse(f.read().decode("utf-8"), name[:-5], packs)


if __name__ == "__main__":
    unittest.main()


def wav(path, samples=None, rate=22050, root_note=60, frac=0, loops=1, loop=(100, 999), fmt=(1, 1, 8),
        chunks=("fmt ", "smpl", "data"), riff=b"RIFF"):
    samples = bytes(range(256)) * 4 if samples is None else samples
    body = b""
    if "fmt " in chunks:
        f = struct.pack("<HHIIHH", fmt[0], fmt[1], rate, rate, 1, fmt[2])
        body += b"fmt " + struct.pack("<I", len(f)) + f
    if "smpl" in chunks:
        sm = struct.pack("<9I", 0, 0, 45351, root_note, frac, 0, 0, loops, 0)
        for _ in range(loops):
            sm += struct.pack("<6I", 0, 0, loop[0], loop[1], 0, 0)
        body += b"smpl" + struct.pack("<I", len(sm)) + sm
    if "data" in chunks:
        body += b"data" + struct.pack("<I", len(samples)) + samples + (b"\0" if len(samples) & 1 else b"")
    with open(path, "wb") as f:
        f.write(riff + struct.pack("<I", 4 + len(body)) + b"WAVE" + body)


SAMPLE = VALID.replace('ay0_a = "lead"', 'ay0_a = "horn"') + """
[patch.horn]
type = "sample"
zones = ["hi.wav", "lo.wav"]
"""


class SampleTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.d = self.dir.name
        wav(os.path.join(self.d, "lo.wav"), root_note=48)
        wav(os.path.join(self.d, "hi.wav"), root_note=72, frac=1 << 31)

    def tearDown(self):
        self.dir.cleanup()

    def horn(self, text=SAMPLE):
        pack = gen.parse(text, "s", self.d)
        return pack, pack["patches"][pack["names"].index("horn")]

    def test_zones_sorted_by_root_with_loop_and_signed_data(self):
        _, horn = self.horn()
        self.assertEqual(horn["type"], 2)
        lo, hi = horn["zones"]
        self.assertAlmostEqual(lo["root"], 440 * 2 ** ((48 - 69) / 12), places=4)
        self.assertAlmostEqual(hi["root"], 440 * 2 ** ((72.5 - 69) / 12), places=4)
        self.assertEqual((lo["loop_start"], lo["loop_end"], lo["rate"]), (100, 1000, 22050))
        self.assertEqual(len(lo["data"]), 1000)
        self.assertEqual((lo["data"][0], lo["data"][128], lo["data"][255]), (-128, 0, 127))

    def test_header(self):
        pack, _ = self.horn()
        h = gen.render([pack], ["s.toml"])
        self.assertIn("static const int8_t MB_REVOICE_ZONE_0_2_0[1000] = {", h)
        self.assertIn("    -128, -127, -126,", h)
        self.assertIn("static const revoice_zone MB_REVOICE_ZONES_0_2[] = {", h)
        self.assertIn("    { MB_REVOICE_ZONE_0_2_0, 100, 1000, 22050, 130.813f },", h)
        self.assertIn("0.0f, 0, 0.0f, MB_REVOICE_ZONES_0_2, 2 },  /* horn */", h)
        self.assertLess(h.index("MB_REVOICE_ZONES_0_2[] = {"), h.index("MB_REVOICE_PATCHES_0[] = {"))


    def test_rejections(self):
        bad = {
            "missing.wav": None,
            "riff.wav": dict(riff=b"RIFX"),
            "nofmt.wav": dict(chunks=("smpl", "data")),
            "nosmpl.wav": dict(chunks=("fmt ", "data")),
            "nodata.wav": dict(chunks=("fmt ", "smpl")),
            "16bit.wav": dict(fmt=(1, 1, 16)),
            "stereo.wav": dict(fmt=(1, 2, 8)),
            "float.wav": dict(fmt=(3, 1, 8)),
            "twoloops.wav": dict(loops=2),
            "noloop.wav": dict(loops=0),
            "loop_past_end.wav": dict(loop=(100, 1024)),
            "loop_at_zero.wav": dict(loop=(0, 900)),
            "loop_short.wav": dict(loop=(100, 150)),
            "loop_backwards.wav": dict(loop=(900, 100)),
            "root_low.wav": dict(root_note=10),
            "root_high.wav": dict(root_note=120),
            "too_long.wav": dict(samples=bytes(70000), loop=(100, 65600)),
        }
        for name, kw in bad.items():
            with self.subTest(name):
                if kw is not None:
                    wav(os.path.join(self.d, name), **kw)
                with self.assertRaises(gen.PackError):
                    self.horn(SAMPLE.replace('"hi.wav", "lo.wav"', f'"{name}"'))
        for label, zones in {"empty": "[]", "five": '["lo.wav", "lo.wav", "lo.wav", "lo.wav", "lo.wav"]',
                             "not a list": '"lo.wav"', "not strings": "[1]"}.items():
            with self.subTest(label), self.assertRaises(gen.PackError):
                self.horn(SAMPLE.replace('["hi.wav", "lo.wav"]', zones))
        for key in ("duty = 0.5", "algorithm = 4", 'shape = "saw"', "cutoff = 4"):
            with self.subTest(key), self.assertRaises(gen.PackError):
                self.horn(SAMPLE + key + "\n")

    def test_main_resolves_zones_beside_the_pack(self):
        src = os.path.join(self.d, "p.toml")
        out = os.path.join(self.d, "p.h")
        with open(src, "w") as f:
            f.write(SAMPLE)
        self.assertEqual(gen.main(["x", src, out]), 0)
        with open(out) as f:
            self.assertIn("MB_REVOICE_ZONES_0_2", f.read())
