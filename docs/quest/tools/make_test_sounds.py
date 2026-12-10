#!/usr/bin/env python3
"""Write the six test sounds the manual's screenshots show.

    python3 make_test_sounds.py <folder>      # for example <library>/Samples/Quest

Nothing here is a recording: every sample is computed, from a fixed seed, with the
standard library only. The sounds exist to give the screens something to draw.
"""
import math, random, struct, sys, wave
from pathlib import Path

SR = 44100
rng = random.Random(16)


def write(path: Path, samples: list[float]) -> None:
    peak = max(1e-9, max(abs(s) for s in samples))
    gain = .89 / peak
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, s * gain)) * 32767)) for s in samples))


def kick(n: int) -> list[float]:
    out, phase = [], 0.0
    for i in range(n):
        t = i / SR
        f = 48 + 130 * math.exp(-t * 34)
        phase += 2 * math.pi * f / SR
        out.append(math.sin(phase) * math.exp(-t * 7.5) + .25 * math.exp(-t * 900) * rng.uniform(-1, 1))
    return out


def snare(n: int) -> list[float]:
    out, lp = [], 0.0
    for i in range(n):
        t = i / SR
        noise = rng.uniform(-1, 1)
        lp += .55 * (noise - lp)
        out.append(.75 * (noise - lp * .4) * math.exp(-t * 19) + .5 * math.sin(2 * math.pi * 186 * t) * math.exp(-t * 26))
    return out


def hat(n: int, decay: float = 85) -> list[float]:
    out, prev = [], 0.0
    for i in range(n):
        t = i / SR
        noise = rng.uniform(-1, 1)
        out.append((noise - prev) * math.exp(-t * decay))
        prev = noise
    return out


def bass(n: int, f: float) -> list[float]:
    out = []
    for i in range(n):
        t = i / SR
        s = sum(math.sin(2 * math.pi * f * k * t) / k for k in range(1, 7))
        out.append(s * (1 - math.exp(-t * 400)) * math.exp(-t * 4.5))
    return out


def mix(length: int, hits: list[tuple[int, list[float], float]]) -> list[float]:
    out = [0.0] * length
    for at, snd, gain in hits:
        for i, s in enumerate(snd):
            if at + i >= length:
                break
            out[at + i] += s * gain
    return out


def main(root: Path) -> None:
    step = SR * 60 // 120 // 4  # a sixteenth at 120 BPM
    bars2 = step * 32
    k, s, h, oh = kick(SR // 3), snare(SR // 4), hat(SR // 12), hat(SR // 4, 22)
    write(root / "Kick.wav", k)
    write(root / "Snare.wav", s)
    write(root / "Hat.wav", h)
    hits = []
    for pos in (0, 6, 10, 16, 19, 22, 26):
        hits.append((pos * step, k, 1.0))
    for pos in (4, 12, 20, 28, 31):
        hits.append((pos * step, s, .8))
    for pos in range(0, 32, 2):
        hits.append((pos * step, oh if pos in (14, 30) else h, .38))
    write(root / "Break_120bpm_2bar.wav", mix(bars2, hits))
    notes = [55.0, 55.0, 65.41, 55.0, 49.0, 55.0, 73.42, 65.41]
    write(root / "Bass_120bpm_2bar.wav",
          mix(bars2, [(i * 4 * step, bass(4 * step, f), 1.0) for i, f in enumerate(notes)]))
    pad = []
    for i in range(SR * 3):
        t = i / SR
        pad.append(sum(math.sin(2 * math.pi * f * t + .7 * math.sin(2 * math.pi * .31 * t + f)) for f in (220, 277.2, 329.6, 440))
                   * min(1, t * 2) * min(1, (3 - t) * 2))
    write(root / "Pad_A.wav", pad)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
