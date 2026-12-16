"""The caustics tile and the boot, sequencer, polymeter and probability pictures."""
import math

from quest_lib import *  # noqa: F401,F403
from quest_lib import AQUA, BODY, BODY_R, DISPLAY, LABEL, LIME, caustic_web, frame, glass, kf, n, pill, star, text


# ── water: the page's backdrop tile ────────────────────────────────────────────────────────────────────────────────
def caustics() -> str:
    """A repeating tile of pool caustics: the web page lays it inside its glass and over its water.

    It stretches to whatever size the page asks for, so one tile can lie flat or in perspective.
    """
    size = 480
    glow = caustic_web(size, size, 46, 7, .085)
    line = caustic_web(size, size, 46, 7, .032)
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {size} {size}" width="{size}" height="{size}" preserveAspectRatio="none" role="presentation">
<path fill="{AQUA}" fill-opacity=".2" fill-rule="evenodd" d="{glow}"/>
<path fill="#e6fcff" fill-rule="evenodd" d="{line}"/>
</svg>
"""


def wave(colour: str = "#e6fcff") -> str:
    """One period of a gentle wave. The page repeats it sideways as a water surface; both ends meet at the same slope."""
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 80 16" width="80" height="16" preserveAspectRatio="none" role="presentation">
<path d="M0 8Q20 2.5 40 8T80 8" fill="none" stroke="{colour}" stroke-width="1.3" vector-effect="non-scaling-stroke"/>
</svg>
"""


# ── chapter 1: boot from the stick ─────────────────────────────────────────────────────────────────────────────────
def boot() -> str:
    sx, sy, sw, sh = 424, 104, 480, 300
    D = 12  # seconds
    css = f"""
.s1{{opacity:0;animation:s1 {D}s linear infinite}}.s2{{opacity:0;animation:s2 {D}s linear infinite}}
.s3{{opacity:0;animation:s3 {D}s linear infinite}}.s4{{animation:s4 {D}s linear infinite}}
{kf('s1', [(0, 1), (28, 1), (31, 0), (100, 0)])}
{kf('s2', [(0, 0), (28, 0), (31, 1), (52, 1), (53, 0), (100, 0)])}
{kf('s3', [(0, 0), (52, 0), (53, 1), (60, 1), (64, 0), (100, 0)])}
{kf('s4', [(0, 0), (58, 0), (64, 1), (97, 1), (100, 0)])}
.stick{{animation:stick {D}s cubic-bezier(.3,.8,.3,1) infinite}}
@keyframes stick{{0%,16%{{transform:translateX(-170px)}}26%,96%{{transform:translateX(0)}}100%{{transform:translateX(-170px)}}}}
.c1{{animation:c1 {D}s linear infinite}}.c2{{animation:c2 {D}s linear infinite}}.c3{{animation:c3 {D}s linear infinite}}
{kf('c1', [(0, 1), (16, 1), (18, .35), (100, .35)])}
{kf('c2', [(0, .35), (16, .35), (18, 1), (31, 1), (33, .35), (100, .35)])}
{kf('c3', [(0, .35), (31, .35), (33, 1), (97, 1), (100, .35)])}
.sel{{animation:selp 1s ease-in-out infinite}}
@keyframes selp{{50%{{stroke-opacity:.35}}}}
.vhs rect{{animation:vhs .5s steps(4,end) infinite}}
@keyframes vhs{{to{{transform:translateY(60px)}}}}
"""
    # stock: plain grey tiles
    stock = ""
    home = ""
    order = [12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3]
    for i in range(16):
        r, c = divmod(i, 4)
        x, y = sx + 28 + c * 108, sy + 52 + r * 58
        stock += f'<rect x="{x}" y="{y}" width="98" height="48" rx="4" fill="#22252f" stroke="#4a4f60" stroke-width="1"/>'
        k = order[i]
        home += (f'<rect x="{x}" y="{y}" width="98" height="48" rx="4" fill="#0c3540" stroke="#2a7488" stroke-width="1"/>'
                 f'<rect x="{x + 6}" y="{y + 6}" width="20" height="13" rx="2" fill="{PADS16[k]}"/>'
                 f'<rect x="{x + 6}" y="{y + 30}" width="{46 + (k * 7) % 34}" height="6" rx="3" fill="#ffffff" fill-opacity=".55"/>')
    menu = (f'{text(LABEL, "BOOT MENU", 14, sx + 32, sy + 44, MUTED, spacing=2)}'
            f'<rect class="sel" x="{sx + 28}" y="{sy + 70}" width="{sw - 56}" height="64" rx="10" fill="#0b303b" stroke="url(#liquidH)" stroke-width="2"/>'
            f'{text(DISPLAY, "DriftOS", 26, sx + 52, sy + 112, "url(#chrome)", spacing=1)}'
            f'<path d="M{sx + sw - 70} {sy + 92}l16 10-16 10z" fill="{LIME}"/>'
            f'<rect x="{sx + 28}" y="{sy + 146}" width="{sw - 56}" height="52" rx="10" fill="#06212a" stroke="{LINE}"/>'
            f'<rect x="{sx + 52}" y="{sy + 167}" width="170" height="10" rx="5" fill="#ffffff" fill-opacity=".18"/>'
            f'<rect x="{sx + 28}" y="{sy + 210}" width="{sw - 56}" height="52" rx="10" fill="#06212a" stroke="{LINE}"/>'
            f'<rect x="{sx + 52}" y="{sy + 231}" width="120" height="10" rx="5" fill="#ffffff" fill-opacity=".18"/>')
    vhs = "".join(f'<rect x="{sx}" y="{sy - 60 + i * 30}" width="{sw}" height="{6 + (i * 5) % 11}" fill="#ffffff" fill-opacity="{n(.10 + (i % 3) * .12)}"/>'
                  for i in range(14))
    chips = ""
    for i, (cls, label) in enumerate([("c1", "START ON STOCK"), ("c2", "INSERT THE STICK"), ("c3", "SELECT DRIFTOS")]):
        y = 300 + i * 46
        chips += (f'<g class="{cls}"><rect x="44" y="{y}" width="330" height="36" rx="18" fill="{INK}" stroke="url(#liquidH)" stroke-width="1"/>'
                  f'<circle cx="64" cy="{y + 18}" r="11" fill="{LIME}"/>{text(LABEL, str(i + 1), 13, 64, y + 23, VOID, "middle")}'
                  f'{text(LABEL, label, 13, 86, y + 23, TEXT, spacing=1.5)}</g>')
    body = f"""
<defs><clipPath id="scr"><rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" rx="12"/></clipPath></defs>
<rect x="{sx - 14}" y="{sy - 14}" width="{sw + 28}" height="{sh + 28}" rx="22" fill="#031116" stroke="url(#chrome)" stroke-width="2"/>
<g clip-path="url(#scr)">
  <rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" fill="#020c10"/>
  <g class="s1"><rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" fill="#14161d"/>{text(LABEL, "STOCK SOFTWARE", 13, sx + 28, sy + 36, STOCK, spacing=2)}{stock}</g>
  <g class="s2">{menu}</g>
  <g class="s4"><rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" fill="#03151b"/>{text(LABEL, "HOME", 13, sx + 28, sy + 36, "#ffffff", spacing=2)}{text(LABEL, "DRIFTOS", 13, sx + sw - 28, sy + 36, LIME, "end", 2)}{home}</g>
  <g class="s3 vhs"><rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" fill="#072029"/>{vhs}{text(LABEL, "TRACKING", 16, sx + sw / 2, sy + sh / 2 + 6, "#ffffff", "middle", 4)}</g>
  <rect x="{sx}" y="{sy}" width="{sw}" height="{n(sh * .45)}" fill="url(#gloss)" opacity=".25"/>
</g>
<rect x="{sx - 56}" y="208" width="42" height="74" rx="8" fill="#031116" stroke="url(#chrome)" stroke-width="1.5"/>
<rect x="{sx - 46}" y="222" width="22" height="46" rx="3" fill="#01070a" stroke="{LINE}"/>
{text(LABEL, "USB", 11, sx - 35, 200, MUTED, "middle", 1.5)}
<g class="stick">
  <rect x="182" y="212" width="150" height="66" rx="14" fill="url(#panel)" stroke="url(#liquid)" stroke-width="1.6"/>
  <rect x="186" y="216" width="142" height="28" rx="11" fill="url(#gloss)" opacity=".5"/>
  <rect x="332" y="226" width="46" height="38" rx="3" fill="url(#chrome)"/>
  <rect x="352" y="233" width="12" height="9" fill="#2a2f4a"/><rect x="352" y="248" width="12" height="9" fill="#2a2f4a"/>
  {text(DISPLAY, "DRIFTOS", 15, 257, 251, "url(#chrome)", "middle", 1)}
  {text(LABEL, "FAT32 STICK", 9, 257, 268, MUTED, "middle", 1)}
</g>
{chips}
"""
    return frame(960, 540, "01", "Start from a stick", "The stock software starts first. The boot menu on the stick then launches DriftOS.",
                 body, css, desc="A USB stick slides into the instrument. The screen goes from the stock software to a boot menu with DriftOS selected, through a burst of VHS tracking, to the DriftOS home screen.")


# ── chapter 3: eight bars ──────────────────────────────────────────────────────────────────────────────────────────
def bars() -> str:
    x0, pitch, sw_, gap = 44, 5.5, 4.3, 1.8
    barw = 16 * pitch + gap

    def row(y: float, filled: int, colour, lit, dashed_from: int) -> str:
        out = ""
        for b in range(8):
            bx = x0 + b * barw
            if b >= dashed_from:
                out += f'<rect x="{n(bx)}" y="{y}" width="{n(16 * pitch - 1.2)}" height="46" rx="4" fill="none" stroke="{STOCK}" stroke-opacity=".45" stroke-dasharray="4 5"/>'
                continue
            for s in range(16):
                on = lit(b, s)
                out += f'<rect x="{n(bx + s * pitch)}" y="{y}" width="{sw_}" height="46" rx="1.5" fill="{colour(b, s)}" fill-opacity="{1 if on else .28}"/>'
        return out

    stock = row(150, 4, lambda b, s: "#aab0c8", lambda b, s: s % 4 == 0 or (b, s) in {(1, 10), (3, 14)}, 4)
    drift = row(318, 8, lambda b, s: PADS16[(b * 2 + s // 8) % 16], lambda b, s: s % 4 == 0 or (s + b) % 7 == 3, 8)
    nums = ""
    for b in range(8):
        cx = x0 + b * barw + 8 * pitch
        nums += text(LABEL, str(b + 1), 12, cx, 216, STOCK if b < 4 else "#4a626a", "middle")
        nums += text(LABEL, str(b + 1), 12, cx, 384, "#ffffff" if b < 4 else LIME, "middle")
    w4, w8 = 4 * barw - gap, 8 * barw - gap
    css = f"""
.pa{{animation:pa 4s linear infinite}}.pb{{animation:pb 8s linear infinite}}
@keyframes pa{{to{{transform:translateX({n(w4)}px)}}}}@keyframes pb{{to{{transform:translateX({n(w8)}px)}}}}
"""
    body = f"""
{text(LABEL, "STOCK", 14, 44, 134, STOCK, spacing=2)}{text(BODY_R, "up to 4 bars", 17, 122, 134, MUTED)}
{stock}<rect class="pa" x="{x0 - 1.5}" y="144" width="3" height="58" rx="1.5" fill="#ffffff"/>
{text(DISPLAY, "64", 46, 916, 194, STOCK, "end", 1)}{text(LABEL, "STEPS", 12, 916, 216, STOCK, "end", 2)}
<path d="M44 256H916" stroke="{LINE}" stroke-dasharray="2 6"/>
{text(LABEL, "DRIFTOS", 14, 44, 302, LIME, spacing=2)}{text(BODY_R, "up to 8 bars", 17, 146, 302, TEXT)}
{drift}<rect class="pb" x="{x0 - 1.5}" y="312" width="3" height="58" rx="1.5" fill="#ffffff"/>
{text(DISPLAY, "128", 46, 916, 362, "url(#chrome)", "end", 1)}{text(LABEL, "STEPS", 12, 916, 384, LIME, "end", 2)}
{nums}
{pill(44, 418, 118, 30, "BAR 1-4")}{text(BODY_R, "bars 1 to 4", 16, 174, 439, MUTED)}
{pill(300, 418, 204, 30, "SHIFT + BAR 1-4", color=LIME)}{text(BODY_R, "bars 5 to 8", 16, 516, 439, TEXT)}
"""
    return frame(960, 540, "03", "Longer patterns", "Same step keys, double the room: a pattern can run for 128 steps instead of 64.",
                 body, css, desc="Two step grids. The stock grid fills four bars, 64 steps. The DriftOS grid fills eight bars, 128 steps. A playhead sweeps each one.")


# ── chapter 3: polymeter ───────────────────────────────────────────────────────────────────────────────────────────
def polymeter() -> str:
    cx, cy = 188, 284
    tracks = [(16, 132, AQUA), (12, 96, IRIS), (7, 60, LIME)]
    u = 0.25
    rings, lanes, css = "", "", ""
    for i, (steps, r, col) in enumerate(tracks):
        dur = steps * u
        dots = "".join(
            f'<circle cx="{n(cx + r * math.sin(2 * math.pi * k / steps))}" cy="{n(cy - r * math.cos(2 * math.pi * k / steps))}" r="{3.2 if k else 4.6}" fill="{col}" fill-opacity="{.5 if k else 1}"/>'
            for k in range(steps))
        rings += (f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="{col}" stroke-opacity=".28"/>{dots}'
                  f'<g style="animation:spin{i} {n(dur)}s steps({steps},end) infinite;transform-origin:{cx}px {cy}px"><circle cx="{cx}" cy="{cy - r}" r="8" fill="none" stroke="#ffffff" stroke-width="2"/><circle cx="{cx}" cy="{cy - r}" r="3" fill="#ffffff"/></g>')
        css += f"@keyframes spin{i}{{to{{transform:rotate(360deg)}}}}"
        ly = 150 + i * 96
        x0, pitch = 372, 34
        cells = "".join(f'<rect x="{x0 + k * pitch}" y="{ly}" width="{pitch - 5}" height="38" rx="6" fill="{col}" fill-opacity="{.5 if k % 4 == 0 else .2}"/>' for k in range(steps))
        ghost = "".join(f'<rect x="{x0 + k * pitch}" y="{ly}" width="{pitch - 5}" height="38" rx="6" fill="none" stroke="#ffffff" stroke-opacity=".10"/>' for k in range(steps, 16))
        css += f"@keyframes lane{i}{{to{{transform:translateX({steps * pitch}px)}}}}"
        lanes += (f'{text(LABEL, f"TRACK {i + 1}", 12, x0, ly - 10, col, spacing=2)}{text(BODY_R, f"{steps} steps", 15, x0 + 84, ly - 10, MUTED)}'
                  f'{cells}{ghost}<rect style="animation:lane{i} {n(dur)}s steps({steps},end) infinite" x="{x0 - 2}" y="{ly - 3}" width="{pitch - 1}" height="44" rx="8" fill="none" stroke="#ffffff" stroke-width="2"/>')
    body = f"""{rings}{text(LABEL, "ONE CLOCK", 11, cx, cy - 2, MUTED, "middle", 2)}{text(LABEL, "3 LOOPS", 11, cx, cy + 14, "#ffffff", "middle", 2)}{lanes}
{pill(372, 430, 300, 30, "TRACK MENU > SEQUENCE + SHIFT")}{text(BODY_R, "RESET, RATE, LENGTH", 16, 686, 451, MUTED)}"""
    return frame(960, 540, "03", "POLYMETER", "Each track can loop its own steps at its own rate, so short loops drift against long ones.",
                 body, css, desc="Three rings with 16, 12 and 7 dots turn on one clock, beside three lanes of 16, 12 and 7 steps whose playheads wrap at different times.")


# ── chapter 3: step probability ────────────────────────────────────────────────────────────────────────────────────
def probability() -> str:
    probs = [100, 50, 100, 25, 100, 75, 100, 50]
    plays = ["HHH", "HMH", "HHH", "MMH", "HHH", "HHM", "HHH", "MHM"]
    x0, tw, gapx, y = 63, 92, 14, 178
    D, passes = 12.0, 3
    slot = 100 / (passes * 8)
    css, tiles = "", ""
    for i, (p, pl) in enumerate(zip(probs, plays)):
        x = x0 + i * (tw + gapx)
        for kind in "HM":
            stops = [(0, 0)]
            for ps in range(passes):
                a = (ps * 8 + i) * slot
                if pl[ps] == kind:
                    stops += [(max(a - .01, 0), 0), (a, 1), (a + slot * .7, 1), (min(a + slot * 2.2, 100), 0)]
            stops.append((100, 0))
            stops = sorted(set(stops))
            css += kf(f"{kind}{i}", stops)
        col = PADS16[i * 2]
        tiles += (f'<rect x="{x}" y="{y}" width="{tw}" height="{tw}" rx="14" fill="url(#panel)" stroke="{col}" stroke-opacity=".7" stroke-width="1.4"/>'
                  f'<rect x="{x + 8}" y="{n(y + 8 + (tw - 16) * (1 - p / 100))}" width="{tw - 16}" height="{n((tw - 16) * p / 100)}" rx="8" fill="{col}" fill-opacity=".30"/>'
                  f'<rect style="opacity:0;animation:H{i} {D}s linear infinite" x="{x}" y="{y}" width="{tw}" height="{tw}" rx="14" fill="{col}"/>'
                  f'<g style="opacity:0;animation:M{i} {D}s linear infinite"><rect x="{x + 3}" y="{y + 3}" width="{tw - 6}" height="{tw - 6}" rx="12" fill="{VOID}" fill-opacity=".8" stroke="{IRIS}" stroke-width="2" stroke-dasharray="5 6"/>'
                  f'<path d="M{x + 34} {y + 34}l24 24m0-24l-24 24" stroke="{IRIS}" stroke-width="3" stroke-linecap="round"/></g>'
                  f'{text(DISPLAY, f"{p}%", 17, x + tw / 2, y - 14, "#ffffff" if p == 100 else col, "middle")}'
                  f'{text(LABEL, f"STEP {i + 1}", 10, x + tw / 2, y + tw + 22, MUTED, "middle", 1.5)}')
    css += f".ph{{animation:ph {D / passes}s steps(8,end) infinite}}@keyframes ph{{to{{transform:translateX({8 * (tw + gapx)}px)}}}}"
    body = f"""{tiles}
<rect class="ph" x="{x0}" y="{y + tw + 34}" width="{tw}" height="5" rx="2.5" fill="#ffffff"/>
<g transform="translate(63 372)"><rect width="18" height="18" rx="5" fill="{LIME}"/></g>{text(BODY_R, "plays", 16, 90, 387, TEXT)}
<g transform="translate(150 372)"><rect x="1" y="1" width="16" height="16" rx="4" fill="none" stroke="{IRIS}" stroke-width="2" stroke-dasharray="3 3"/></g>{text(BODY_R, "loses: no note, no locks, no ratchets", 16, 177, 387, TEXT)}
{pill(63, 418, 318, 30, "SEQUENCE: SHIFT + TURN KNOB 3")}{text(BODY_R, "with a step held, it sets that step", 16, 394, 439, MUTED)}"""
    return frame(960, 540, "03", "STEP PROBABILITY", "Give a step a chance to play, from 0 to 100 %. A step that loses plays nothing.",
                 body, css, desc="Eight steps labelled with chances from 25 to 100 percent. As the playhead passes, sure steps always flash while the others sometimes flash and sometimes show a miss.")


JOBS = {"caustics.svg": caustics, "wave.svg": wave, "wave-lime.svg": lambda: wave(LIME), "boot-stick.svg": boot, "sequencer-bars.svg": bars, "polymeter.svg": polymeter,
        "probability.svg": probability}
