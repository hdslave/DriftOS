"""MIDI FX, modulation, sync and round-trip pictures."""
import math

from quest_lib import *  # noqa: F401,F403
from quest_lib import BODY, BODY_R, DISPLAY, LABEL, frame, glass, kf, n, pill, star, text


# ── chapter 7: MIDI FX ─────────────────────────────────────────────────────────────────────────────────────────────
def midifx() -> str:
    D = 3.2
    # one held key in
    key_in = (f'{glass(44, 128, 170, 220, 14, LINE)}{text(LABEL, "YOU HOLD", 10, 62, 154, MUTED, spacing=1.5)}'
              f'{text(DISPLAY, "1 KEY", 18, 62, 180, "#ffffff", spacing=1)}'
              + "".join(f'<path d="M58 {200 + r * 22}H200" stroke="#ffffff" stroke-opacity=".08"/>' for r in range(6))
              + f'<rect x="62" y="270" width="134" height="16" rx="5" fill="{AQUA}"/>')
    # three slots in series
    slots = ""
    for i, (name, col) in enumerate([("ARP", IRIS), ("NOTE ECHO", "#86c5ff"), ("VELOCITY", MINT)]):
        x = 262 + i * 118
        slots += (f'{glass(x, 196, 104, 84, 12, col)}{text(LABEL, f"SLOT {i + 1}", 9, x + 52, 220, MUTED, "middle", 1.5)}'
                  f'{text(LABEL, name, 12, x + 52, 252, col, "middle", 1)}')
        if i:
            slots += f'<path class="flow" d="M{x - 14} 238H{x}" stroke="#ffffff" stroke-width="2"/>'
    slots += f'<path class="flow" d="M214 238H262" stroke="#ffffff" stroke-width="2"/><path class="flow" d="M{262 + 2 * 118 + 104} 238H640" stroke="#ffffff" stroke-width="2"/>'
    # the notes that come out: an up-down arpeggio with quieter echoes
    ox, oy, cw, rh = 660, 172, 30, 22
    arp = [0, 2, 4, 5, 4, 2, 0, 2]
    out = f'{glass(640, 128, 276, 220, 14, "url(#liquidH)")}{text(LABEL, "THE SYNTH PLAYS", 10, 660, 154, MUTED, spacing=1.5)}'
    out += "".join(f'<path d="M654 {oy + 12 + r * rh}H902" stroke="#ffffff" stroke-opacity=".08"/>' for r in range(7))
    for i, deg in enumerate(arp):
        x, y = ox + i * cw, oy + (5 - deg) * rh + 6
        st = f' style="animation-delay:{n(i * D / 8)}s"'
        out += (f'<rect x="{x}" y="{y}" width="{cw - 5}" height="13" rx="4" fill="{IRIS}" fill-opacity=".28"/>'
                f'<rect class="nt"{st} x="{x}" y="{y}" width="{cw - 5}" height="13" rx="4" fill="{IRIS}"/>')
        if i + 2 < 8:
            st2 = f' style="animation-delay:{n((i + 2) * D / 8)}s"'
            out += f'<rect class="ec"{st2} x="{x + 2 * cw}" y="{y + 3}" width="{cw - 5}" height="7" rx="3.5" fill="#86c5ff"/>'
    names = ["GATE", "VELOCITY", "SHIFT", "NOTE ECHO", "ARP", "RATCHET", "SWING", "PITCH"]
    chips, x = "", 44
    for nm in names:
        w = LABEL.measure(nm, 11, 1) + 26
        chips += pill(x, 386, w, 28, nm, color=LIME if nm in ("ARP", "NOTE ECHO", "VELOCITY") else TEXT, size=11)
        x += w + 8
    css = f"""
.nt{{opacity:0;animation:nt {D}s linear infinite}}@keyframes nt{{0%{{opacity:1}}10%{{opacity:1}}22%,100%{{opacity:0}}}}
.ec{{opacity:0;animation:ec {D}s linear infinite}}@keyframes ec{{0%{{opacity:.75}}10%{{opacity:.75}}22%,100%{{opacity:0}}}}
.flow{{stroke-dasharray:4 6;animation:flow .8s linear infinite}}@keyframes flow{{to{{stroke-dashoffset:-20}}}}
"""
    body = f"""{key_in}{slots}{out}{chips}
{text(BODY_R, "The eight MIDI FX. FREEZE TO PATTERN writes what they play into steps and locks.", 16, 44, 448, MUTED)}"""
    return frame(960, 540, "07", "MIDI FX", "Three MIDI FX slots in series on MIDI, External Synth and PLUGIN tracks.",
                 body, css, desc="One held key enters three MIDI FX slots, Arp, Note Echo and Velocity, and comes out as a climbing and falling run of notes with quieter echoes.")


# ── chapter 8: modulation and recorded motion ──────────────────────────────────────────────────────────────────────
def modmotion() -> str:
    T = 2.4
    period = 150
    sx, sy, sw_, sh = 44, 112, 300, 130  # the trace keeps below the ONE LFO label
    sine = "M" + "L".join(f"{n(sx - period + k * 5)} {n(sy + 76 - 36 * math.sin(2 * math.pi * k * 5 / period))}" for k in range((sw_ + 2 * period) // 5 + 1))

    def knob(cx: float, cy: float, col: str, cls: str, label: str, sub: str, chip: str, chipcol: str) -> str:
        ticks = "".join(
            f'<path d="M{n(cx + 46 * math.sin(a))} {n(cy - 46 * math.cos(a))}L{n(cx + 52 * math.sin(a))} {n(cy - 52 * math.cos(a))}" stroke="#ffffff" stroke-opacity=".35"/>'
            for a in [math.radians(d) for d in range(-135, 136, 27)])
        w = LABEL.measure(chip, 10, 1) + 22
        return (f'{ticks}<circle cx="{cx}" cy="{cy}" r="38" fill="url(#panel)" stroke="{col}" stroke-width="2"/>'
                f'<circle cx="{cx}" cy="{cy - 12}" r="24" fill="url(#gloss)" opacity=".25"/>'
                f'<g class="{cls}" style="transform-origin:{cx}px {cy}px"><path d="M{cx} {cy - 8}V{cy - 32}" stroke="{col}" stroke-width="4" stroke-linecap="round"/></g>'
                f'{text(LABEL, label, 11, cx, cy + 66, "#ffffff", "middle", 1.5)}{text(BODY_R, sub, 14, cx, cy + 86, MUTED, "middle")}'
                f'{pill(cx - w / 2, cy - 86, w, 22, chip, color=chipcol, size=10)}')

    # a recorded lane: one value per step
    lx, ly, lh = 104, 330, 78
    steps = 32
    pitch = (916 - lx) / steps
    vals = [.5 + .42 * math.sin(i / 32 * 2 * math.pi * 1.5) * (0.6 + 0.4 * math.cos(i / 5)) for i in range(steps)]
    lane = "".join(f'<rect x="{n(lx + i * pitch)}" y="{n(ly + lh - v * lh)}" width="{n(pitch - 3)}" height="{n(v * lh)}" rx="3" fill="{PADS16[i // 2]}" fill-opacity=".8"/>'
                   for i, v in enumerate(vals))
    css = f"""
.scroll{{animation:scroll {T}s linear infinite}}@keyframes scroll{{to{{transform:translateX({period}px)}}}}
.k1{{animation:k1 {T}s ease-in-out infinite}}@keyframes k1{{0%,100%{{transform:rotate(0deg)}}25%{{transform:rotate(-100deg)}}75%{{transform:rotate(100deg)}}}}
.k2{{animation:k2 {T}s ease-in-out infinite}}@keyframes k2{{0%,100%{{transform:rotate(0deg)}}25%{{transform:rotate(45deg)}}75%{{transform:rotate(-45deg)}}}}
.mp{{animation:mp 6.4s linear infinite}}@keyframes mp{{to{{transform:translateX({n(916 - lx)}px)}}}}
.feed{{stroke-dasharray:4 6;animation:feed .8s linear infinite}}@keyframes feed{{to{{stroke-dashoffset:-20}}}}
"""
    body = f"""
<defs><clipPath id="sc"><rect x="{sx}" y="{sy}" width="{sw_}" height="{sh}" rx="12"/></clipPath></defs>
{glass(sx, sy, sw_, sh, 12, LINE)}{text(LABEL, "ONE LFO", 11, sx + 16, sy + 24, LIME, spacing=2)}
<g clip-path="url(#sc)"><path class="scroll" d="{sine}" fill="none" stroke="url(#liquidH)" stroke-width="3"/></g>
<path class="feed" d="M{sx + sw_} {sy + sh / 2}H466M574 {sy + sh / 2}H706" fill="none" stroke="#ffffff" stroke-opacity=".7" stroke-width="1.5"/>
{knob(520, 178, AQUA, "k1", "DESTINATION", "depth", "STOCK + DRIFTOS", TEXT)}
{knob(760, 178, IRIS, "k2", "DESTINATION 2", "its own depth, either way", "DRIFTOS", LIME)}
<path d="M44 296H916" stroke="{LINE}" stroke-dasharray="2 6"/>
<rect x="44" y="{ly + 20}" width="44" height="38" rx="9" fill="{INK}" stroke="url(#liquidH)"/>{text(DISPLAY, "M", 20, 66, ly + 47, LIME, "middle")}
<rect x="{lx - 4}" y="{ly - 6}" width="{916 - lx + 4}" height="{lh + 12}" rx="8" fill="#020c10" stroke="{LINE}"/>{lane}
<rect class="mp" x="{lx - 1}" y="{ly - 6}" width="3" height="{lh + 12}" fill="#ffffff"/>
{text(LABEL, "RECORDED MOTION", 11, lx, ly + lh + 30, "#ffffff", spacing=2)}{text(BODY_R, "turn a knob while recording and its moves become a lane in the pattern", 15, lx + 172, ly + lh + 30, MUTED)}
"""
    return frame(960, 540, "08", "Modulation", "One LFO can drive two destinations, and your knob moves record as motion lanes.",
                 body, css, desc="A scrolling sine wave feeds two knobs that swing in opposite directions by different amounts. Below, a lane of recorded knob values plays under a moving playhead.")


# ── chapter 9: sync ────────────────────────────────────────────────────────────────────────────────────────────────
def linksync() -> str:
    cx, cy, R = 480, 248, 78
    beat = 0.5
    nodes = [(170, 190, "SP-16", "DRIFTOS", LIME), (790, 170, "LAPTOP", "A LINK APP", AQUA), (790, 330, "PHONE", "A LINK APP", IRIS)]
    ring = f'<circle cx="{cx}" cy="{cy}" r="{R}" fill="none" stroke="url(#liquid)" stroke-width="2"/><circle cx="{cx}" cy="{cy}" r="{R + 16}" fill="none" stroke="#ffffff" stroke-opacity=".15" stroke-dasharray="2 8"/>'
    for b in range(4):
        a = b * math.pi / 2
        ring += (f'<circle cx="{n(cx + R * math.sin(a))}" cy="{n(cy - R * math.cos(a))}" r="9" fill="{INK}" stroke="#ffffff" stroke-width="1.5"/>'
                 f'<circle class="bt" style="animation-delay:{n(b * beat)}s" cx="{n(cx + R * math.sin(a))}" cy="{n(cy - R * math.cos(a))}" r="9" fill="{LIME}"/>')
    ring += (f'<g class="hand" style="transform-origin:{cx}px {cy}px"><path d="M{cx} {cy}V{cy - R + 14}" stroke="#ffffff" stroke-width="3" stroke-linecap="round"/></g>'
             f'<circle cx="{cx}" cy="{cy}" r="6" fill="#ffffff"/>'
             f'{text(LABEL, "TEMPO + PHASE", 10, cx, cy + R + 44, MUTED, "middle", 2)}')
    out = ""
    for x, y, a, b_, col in nodes:
        w = 190
        out += (f'<path class="wire" d="M{x} {y}L{cx} {cy}" stroke="{col}" stroke-width="1.5" stroke-opacity=".8"/>'
                f'{glass(x - w / 2, y - 38, w, 76, 14, col)}'
                f'<circle cx="{x - w / 2 + 26}" cy="{y}" r="9" fill="{INK}" stroke="{col}"/><circle class="lampb" cx="{x - w / 2 + 26}" cy="{y}" r="9" fill="{col}"/>'
                f'{text(DISPLAY, a, 15, x - w / 2 + 46, y - 2, "#ffffff", spacing=.8)}{text(LABEL, b_, 9, x - w / 2 + 46, y + 16, MUTED, spacing=1.5)}')
    srcs, x = "", 44
    for nm in ["INTERNAL", "PRO DJ LINK", "AUDIO IN", "ABLETON LINK", "DIN MIDI", "USB MIDI"]:
        hot = nm == "ABLETON LINK"
        w = LABEL.measure(nm, 11, 1) + 26
        srcs += pill(x, 420, w, 28, nm, color=LIME if hot else TEXT, stroke="url(#liquidH)" if hot else LINE, size=11)
        x += w + 8
    css = f"""
.hand{{animation:hand {4 * beat}s linear infinite}}@keyframes hand{{to{{transform:rotate(360deg)}}}}
.bt{{opacity:0;animation:bt {4 * beat}s linear infinite}}@keyframes bt{{0%{{opacity:1}}18%{{opacity:.2}}30%,100%{{opacity:0}}}}
.lampb{{opacity:.15;animation:lampb {beat}s linear infinite}}@keyframes lampb{{0%{{opacity:1}}50%,100%{{opacity:.15}}}}
.wire{{stroke-dasharray:3 7;animation:wire 1s linear infinite}}@keyframes wire{{to{{stroke-dashoffset:-20}}}}
"""
    body = f"""{out}{ring}{text(LABEL, "UTILITY > SYNC > SYNC SOURCE SELECT", 10, 44, 406, MUTED, spacing=2)}{srcs}"""
    return frame(960, 540, "09", "Ableton Link", "Ableton Link shares tempo and phase over the network. It joins the sync sources in UTILITY.",
                 body, css, desc="An SP-16 running DriftOS, a laptop and a phone blink together around a four-beat ring. A row of six sync sources has Ableton Link highlighted.")


# ── chapter 10: stock projects, there and back ──────────────────────────────────────────────────────────────────────
def roundtrip() -> str:
    D = 7
    lx, rx, cy = 44, 676, 120

    def card(x: float, title: str, sub: str, col: str, chrome: bool) -> str:
        return (f'{glass(x, cy, 240, 150, 16, col)}'
                f'<path d="M{x + 24} {cy + 26}h60l16 16v68h-76z" fill="{INK}" stroke="{col}" stroke-width="1.5"/><path d="M{x + 84} {cy + 26}v16h16" fill="none" stroke="{col}" stroke-width="1.5"/>'
                f'<path d="M{x + 36} {cy + 62}h52M{x + 36} {cy + 76}h52M{x + 36} {cy + 90}h34" stroke="{col}" stroke-opacity=".6" stroke-width="2" stroke-linecap="round"/>'
                f'{text(DISPLAY, title, 15, x + 118, cy + 66, "url(#chrome)" if chrome else STOCK, spacing=.8)}'
                f'{text(LABEL, sub, 9, x + 118, cy + 88, MUTED, spacing=1.5)}')

    ax0, ax1 = lx + 240 + 16, rx - 16
    css = f"""
.go{{animation:go {D}s cubic-bezier(.5,0,.3,1) infinite}}
@keyframes go{{0%,4%{{transform:translateX(0);opacity:0}}8%{{opacity:1}}40%{{transform:translateX({ax1 - ax0 - 30}px);opacity:1}}45%,100%{{transform:translateX({ax1 - ax0 - 30}px);opacity:0}}}}
.back{{animation:back {D}s cubic-bezier(.5,0,.3,1) infinite}}
@keyframes back{{0%,50%{{transform:translateX(0);opacity:0}}54%{{opacity:1}}90%{{transform:translateX(-{ax1 - ax0 - 60}px);opacity:1}}95%,100%{{transform:translateX(-{ax1 - ax0 - 60}px);opacity:0}}}}
"""
    rows = [("First four bars of each pattern", "bars 5 to 8 stay in the package for DriftOS"),
            ("GRAIN and WAVE", "play as TIME STRETCH OFF"),
            ("FLAC and MP3 samples", "are converted to WAV"),
            ("Effects with no stock twin", "are written as Off")]
    notes = ""
    for i, (a, b) in enumerate(rows):
        y = 356 + i * 28
        notes += (f'<circle cx="52" cy="{y - 5}" r="4" fill="{IRIS}"/>{text(BODY, a, 16, 66, y, TEXT)}'
                  f'{text(BODY_R, b, 16, 66 + BODY.measure(a, 16) + 10, y, MUTED)}')
    body = f"""
{card(lx, "STOCK", "PROJECT", "#8f93a8", False)}{card(rx, "DRIFTOS", "NATIVE PROJECT", AZURE, True)}
<path d="M{ax0} {cy + 48}H{ax1}m-12-8l12 8-12 8" fill="none" stroke="{LIME}" stroke-width="2"/>{text(LABEL, "OPEN", 12, (ax0 + ax1) / 2, cy + 36, LIME, "middle", 2)}
<path d="M{ax1} {cy + 110}H{ax0}m12-8l-12 8 12 8" fill="none" stroke="{AQUA}" stroke-width="2"/>{text(LABEL, "EXPORT", 12, (ax0 + ax1) / 2, cy + 136, AQUA, "middle", 2)}
<rect class="go" x="{ax0}" y="{cy + 37}" width="30" height="22" rx="5" fill="#aab0c8"/>
<g class="back"><rect x="{ax1 - 30}" y="{cy + 99}" width="30" height="22" rx="5" fill="#aab0c8"/><rect x="{ax1 + 4}" y="{cy + 103}" width="22" height="14" rx="4" fill="{LIME}"/></g>
<rect x="{(ax0 + ax1) / 2 - 150}" y="{cy + 160}" width="300" height="30" rx="15" fill="{INK}" stroke="url(#liquidH)"/>
<rect x="{(ax0 + ax1) / 2 - 136}" y="{cy + 168}" width="22" height="14" rx="4" fill="{LIME}"/>{text(LABEL, "SIDECAR KEEPS THE EXTRAS", 10.5, (ax0 + ax1) / 2 + 14, cy + 179.5, "#ffffff", "middle", 1.2)}
{text(LABEL, "WHAT A STOCK EXPORT CHANGES", 11, 44, 326, MUTED, spacing=2)}{notes}
"""
    return frame(960, 540, "10", "Round trip", "DriftOS opens projects made on the stock software, and can export back to it.",
                 body, css, desc="A project file travels from a stock project card to a DriftOS project card, then back again with a small sidecar file riding along. A list names what a stock export changes.")


JOBS = {"midi-fx.svg": midifx, "modulation.svg": modmotion, "link-sync.svg": linksync, "round-trip.svg": roundtrip}
