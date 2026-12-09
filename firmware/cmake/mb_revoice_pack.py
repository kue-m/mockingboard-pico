"""Usage: python3 mb_revoice_pack.py VOICE [VOICE ...] OUT.h    (VOICE = PACK.toml or MB)"""
import math
import struct
import sys
import tomllib
from pathlib import Path

SAMPLE_RATE = 50000
OPS = 4
VOICES = ("ay0_a", "ay0_b", "ay0_c", "ay1_a", "ay1_b", "ay1_c")
NAME_LEN = 16
MAX_VOICES = 15
STOCK = "MB"
RESERVED_NAME = "MOCKINGBOARD C"
TYPES = ("fm", "wave", "sample")
MAX_ZONES = 4
SAMPLE_KEYS = {"type", "zones"}
SHAPES = ("pulse", "saw", "triangle", "2a03_triangle")
FM_KEYS = {"type", "algorithm", "feedback", "brightness", "op", "cutoff"}
WAVE_KEYS = {"type", "shape", "duty", "duty_min", "duty_max", "pwm_hz", "cutoff"}
PWM_KEYS = ("duty_min", "duty_max", "pwm_hz")


class PackError(ValueError):
    pass


def _int(table, key, lo, hi, where):
    if key not in table:
        raise PackError(f"{where}: missing '{key}'")
    v = table[key]
    if not isinstance(v, int) or isinstance(v, bool) or not lo <= v <= hi:
        raise PackError(f"{where}: '{key}' must be an integer {lo}-{hi}, got {v!r}")
    return v


def _num(table, key, lo, hi, where):
    if key not in table:
        raise PackError(f"{where}: missing '{key}'")
    v = table[key]
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not lo <= v <= hi:
        raise PackError(f"{where}: '{key}' must be a number {lo}-{hi}, got {v!r}")
    return float(v)


def tl_to_level(tl):
    return 0 if tl >= 127 else round(32767 * 10 ** (-0.75 * tl / 20))


def cutoff_to_alpha(hz):
    return 0 if hz == 0 else round(32768 * (1 - math.exp(-2 * math.pi * hz / SAMPLE_RATE)))


def _check_keys(table, allowed, where):
    extra = sorted(set(table) - allowed)
    if extra:
        raise PackError(f"{where}: unexpected {', '.join(repr(k) for k in extra)} (allowed: {', '.join(sorted(allowed))})")


def parse_fm_patch(table, where):
    _check_keys(table, FM_KEYS, where)
    ops = table.get("op")
    if not isinstance(ops, list) or len(ops) != OPS:
        raise PackError(f"{where}: needs exactly {OPS} op entries")
    muls, levels = [], []
    for i, op in enumerate(ops):
        muls.append(_int(op, "mul", 1, 15, f"{where} op {i + 1}"))
        levels.append(tl_to_level(_int(op, "tl", 0, 127, f"{where} op {i + 1}")))
    active = [m for m, lv in zip(muls, levels) if lv]
    if not active:
        raise PackError(f"{where}: every operator is silent")
    if math.gcd(*active) != 1:
        raise PackError(f"{where}: active operator multiples {active} share a factor, so the pitch would not match the AY")
    return {
        "type": 0,
        "algorithm": _int(table, "algorithm", 0, 7, where),
        "feedback": _int(table, "feedback", 0, 7, where),
        "mul": muls,
        "level": levels,
        "brightness": round(32767 * _num(table, "brightness", 0, 1, where)),
        "shape": 0,
        "duty": 0,
        "duty_span": 0,
        "pwm_hz": 0.0,
        "zones": [],
    }


def parse_pulse_width(table, where):
    sweep = [k for k in PWM_KEYS if k in table]
    if "duty" in table and sweep:
        raise PackError(f"{where}: use either 'duty' or {', '.join(PWM_KEYS)}, not both")
    if not sweep:
        return round(65536 * _num(table, "duty", 0.05, 0.95, where)), 0, 0.0
    lo = round(65536 * _num(table, "duty_min", 0.05, 0.95, where))
    hi = round(65536 * _num(table, "duty_max", 0.05, 0.95, where))
    if lo >= hi:
        raise PackError(f"{where}: 'duty_min' must be below 'duty_max'")
    return lo, hi - lo, _num(table, "pwm_hz", 0.05, 20, where)


def parse_wave_patch(table, where):
    _check_keys(table, WAVE_KEYS, where)
    shape = table.get("shape")
    if shape not in SHAPES:
        raise PackError(f"{where}: 'shape' must be one of {', '.join(SHAPES)}, got {shape!r}")
    duty, duty_span, pwm_hz = 0, 0, 0.0
    if shape == "pulse":
        duty, duty_span, pwm_hz = parse_pulse_width(table, where)
    elif any(k in table for k in ("duty",) + PWM_KEYS):
        raise PackError(f"{where}: pulse width keys apply to the pulse shape only")
    return {
        "type": 1,
        "algorithm": 0,
        "feedback": 0,
        "mul": [1] * OPS,
        "level": [0] * OPS,
        "brightness": 0,
        "shape": SHAPES.index(shape),
        "duty": duty,
        "duty_span": duty_span,
        "pwm_hz": pwm_hz,
        "zones": [],
    }


def read_zone(path, where):
    try:
        data = Path(path).read_bytes()
    except OSError as e:
        raise PackError(f"{where}: cannot read {path}: {e.strerror}")
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise PackError(f"{where}: {path} is not a WAV file")
    chunks, p = {}, 12
    while p + 8 <= len(data):
        cid, size = data[p:p + 4], struct.unpack("<I", data[p + 4:p + 8])[0]
        chunks[cid] = data[p + 8:p + 8 + size]
        p += 8 + size + (size & 1)
    for cid in (b"fmt ", b"smpl", b"data"):
        if cid not in chunks:
            raise PackError(f"{where}: {path} has no '{cid.decode().strip()}' chunk")
    fmt, channels, rate, _, _, bits = struct.unpack("<HHIIHH", chunks[b"fmt "][:16])
    if (fmt, channels, bits) != (1, 1, 8):
        raise PackError(f"{where}: {path} must be 8-bit mono PCM")
    smpl = chunks[b"smpl"]
    note, frac = struct.unpack("<II", smpl[12:20])
    loops = struct.unpack("<I", smpl[28:32])[0]
    if loops != 1 or len(smpl) < 60:
        raise PackError(f"{where}: {path} must have exactly one loop")
    start, last = struct.unpack("<II", smpl[44:52])
    pcm = chunks[b"data"]
    if last >= 65535:
        raise PackError(f"{where}: {path} is longer than 65535 samples")
    if not 0 < start < last < len(pcm) or last - start < 64:
        raise PackError(f"{where}: {path} loop {start}-{last} does not fit its {len(pcm)} samples")
    root = 440 * 2 ** ((note + frac / 2 ** 32 - 69) / 12)
    if not 20 <= root <= 5000:
        raise PackError(f"{where}: {path} root {root:.1f} Hz is out of range")
    return {"data": [b - 128 for b in pcm[:last + 1]], "loop_start": start, "loop_end": last + 1, "rate": rate, "root": root}


def parse_sample_patch(table, where, base):
    _check_keys(table, SAMPLE_KEYS, where)
    files = table.get("zones")
    if not isinstance(files, list) or not 1 <= len(files) <= MAX_ZONES or not all(isinstance(f, str) for f in files):
        raise PackError(f"{where}: 'zones' must list 1-{MAX_ZONES} WAV files")
    zones = sorted((read_zone(Path(base) / f, where) for f in files), key=lambda z: z["root"])
    return {
        "type": 2,
        "algorithm": 0,
        "feedback": 0,
        "mul": [1] * OPS,
        "level": [0] * OPS,
        "brightness": 0,
        "shape": 0,
        "duty": 0,
        "duty_span": 0,
        "pwm_hz": 0.0,
        "zones": zones,
    }


def parse_patch(name, table, base="."):
    where = f"patch '{name}'"
    kind = table.get("type", "fm")
    if kind not in TYPES:
        raise PackError(f"{where}: 'type' must be one of {', '.join(TYPES)}, got {kind!r}")
    if kind == "fm":
        patch = parse_fm_patch(table, where)
    elif kind == "wave":
        patch = parse_wave_patch(table, where)
    else:
        patch = parse_sample_patch(table, where, base)
    patch["cutoff"] = _num(table, "cutoff", 0.5, 32, where) if "cutoff" in table else 0.0
    return patch


def pack_name(doc, stem):
    name = doc.get("name", stem)
    if not isinstance(name, str) or not 1 <= len(name) <= NAME_LEN:
        raise PackError(f"pack: 'name' must be 1-{NAME_LEN} characters, got {name!r}")
    if any(not 0x20 <= ord(c) <= 0x7E for c in name):
        raise PackError(f"pack: 'name' must be printable ASCII, got {name!r}")
    name = name.upper()
    if name == RESERVED_NAME:
        raise PackError(f"pack: the name {RESERVED_NAME} is the stock AY voice")
    return name


def parse(text, stem="PACK", base="."):
    doc = tomllib.loads(text)
    patches = doc.get("patch")
    if not isinstance(patches, dict) or not patches:
        raise PackError("pack: needs at least one [patch.<name>]")
    names = list(patches)
    parsed = [parse_patch(n, patches[n], base) for n in names]
    voices = doc.get("voices")
    if not isinstance(voices, dict):
        raise PackError("pack: needs a [voices] table")
    voice_patch = []
    for v in VOICES:
        if voices.get(v) not in names:
            raise PackError(f"voices: '{v}' must name a patch ({', '.join(names)})")
        voice_patch.append(names.index(voices[v]))
    return {
        "name": pack_name(doc, stem),
        "names": names,
        "patches": parsed,
        "voice_patch": voice_patch,
        "ladder_unit": _int(doc, "ladder_unit", 0, 64, "pack"),
        "lpf_alpha": cutoff_to_alpha(_int(doc, "lpf_hz", 0, SAMPLE_RATE // 2, "pack")),
    }


def c_float(x):
    text = f"{x:.6g}"
    return (text if any(c in text for c in ".e") else text + ".0") + "f"


def list_id(names):
    h = 0x811C9DC5
    for b in "\n".join(names).encode("ascii"):
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def render(voices, sources):
    if not 1 <= len(voices) <= MAX_VOICES:
        raise PackError(f"build: 1-{MAX_VOICES} voices, got {len(voices)}")
    packs = [v for v in voices if v is not None]
    if not packs:
        raise PackError("build: needs at least one pack (MB alone is the stock build)")
    names = [RESERVED_NAME if v is None else v["name"] for v in voices]
    if len(set(names)) != len(names):
        raise PackError(f"build: voice names must differ, got {', '.join(names)}")
    pack_of, k = [], 0
    for v in voices:
        pack_of.append(-1 if v is None else k)
        k += v is not None
    lines = [
        f"/* Generated from {', '.join(sources)} by mb_revoice_pack.py. */",
        "#pragma once",
        '#include "mb_revoice_pack.h"',
        "",
        f"#define MB_REVOICE_PACK_COUNT {len(packs)}",
        f"#define MB_VOICE_COUNT {len(voices)}",
        f"#define MB_VOICE_LIST_ID 0x{list_id(names):08X}u",
        "",
    ]
    for k, pack in enumerate(packs):
        for j, p in enumerate(pack["patches"]):
            if not p["zones"]:
                continue
            for z, zone in enumerate(p["zones"]):
                lines.append(f"static const int8_t MB_REVOICE_ZONE_{k}_{j}_{z}[{len(zone['data'])}] = {{")
                for i in range(0, len(zone["data"]), 24):
                    lines.append("    " + ", ".join(str(v) for v in zone["data"][i:i + 24]) + ",")
                lines += ["};", ""]
            lines.append(f"static const revoice_zone MB_REVOICE_ZONES_{k}_{j}[] = {{")
            for z, zone in enumerate(p["zones"]):
                lines.append(f"    {{ MB_REVOICE_ZONE_{k}_{j}_{z}, {zone['loop_start']}, {zone['loop_end']}, "
                             f"{zone['rate']}, {c_float(zone['root'])} }},")
            lines += ["};", ""]
        lines.append(f"static const revoice_patch MB_REVOICE_PATCHES_{k}[] = {{")
        for j, (name, p) in enumerate(zip(pack["names"], pack["patches"])):
            muls = ", ".join(str(m) for m in p["mul"])
            levels = ", ".join(str(lv) for lv in p["level"])
            zones = f"MB_REVOICE_ZONES_{k}_{j}, {len(p['zones'])}" if p["zones"] else "0, 0"
            lines.append(f"    {{ {p['algorithm']}, {p['feedback']}, {{ {muls} }}, {{ {levels} }}, {p['brightness']}, "
                         f"{p['type']}, {p['shape']}, {p['duty']}, "
                         f"{c_float(p['cutoff'])}, {p['duty_span']}, {c_float(p['pwm_hz'])}, {zones} }},  /* {name} */")
        lines += ["};", ""]
    lines.append("static const revoice_pack MB_REVOICE_PACKS[MB_REVOICE_PACK_COUNT] = {")
    for k, pack in enumerate(packs):
        lines.append(f"    {{ MB_REVOICE_PATCHES_{k}, {len(pack['patches'])}, "
                     f"{{ {', '.join(str(i) for i in pack['voice_patch'])} }}, "
                     f"{pack['ladder_unit']}, {pack['lpf_alpha']} }},  /* {pack['name']} */")
    lines += ["};", ""]
    lines.append("/* The pack each voice plays, or -1 for the stock AY sound. */")
    lines.append(f"static const int8_t MB_VOICE_PACK[MB_VOICE_COUNT] = {{ {', '.join(str(k) for k in pack_of)} }};")
    lines.append("")
    lines.append(f"static const char MB_VOICE_NAMES[MB_VOICE_COUNT][{NAME_LEN + 1}] = {{")
    lines += [f'    "{n}",' for n in names]
    lines += ["};", ""]
    return "\n".join(lines)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    srcs, out = argv[1:-1], argv[-1]
    files = [src.replace("\\", "/").split("/")[-1] for src in srcs]
    voices = []
    for src, file in zip(srcs, files):
        if src == STOCK:
            voices.append(None)
            continue
        with open(src, "rb") as f:
            text = f.read().decode("utf-8")
        try:
            voices.append(parse(text, file.rsplit(".", 1)[0], Path(src).parent))
        except (PackError, tomllib.TOMLDecodeError) as e:
            print(f"{src}: {e}", file=sys.stderr)
            return 1
    try:
        header = render(voices, files)
    except PackError as e:
        print(f"{out}: {e}", file=sys.stderr)
        return 1
    with open(out, "w") as f:
        f.write(header)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
