"""DriftOS Quest pictures: the smaller changes (twelve of them, one animated tile each) and the README divider."""
import math
import random

from quest_lib import *  # noqa: F401,F403
from quest_lib import BODY_R, LABEL, frame, glass, n, star, text

DARK = "#020c10"
CELL = "#06212a"


def _css(name: str, body: str) -> str:
    return "@keyframes " + name + "{" + body + "}"


def _steps(cx: float, cy: float, c: str):
    """Hold several steps, turn one knob: every held step takes the lock."""
    out, held = "", (0, 2, 3)
    for i in range(5):
        x = cx - 88 + i * 26
        on = i in held
        cls = ' class="q1h"' if on else ""
        out += (f'<rect x="{n(x)}" y="{n(cy + 2)}" width="20" height="20" rx="5" fill="{c if on else CELL}" '
                f'fill-opacity="{0.3 if on else 1}" stroke="{c if on else LINE}" stroke-width="1.4"{cls}/>')
        if on:
            out += f'<rect class="q1b" x="{n(x + 5)}" y="{n(cy - 24)}" width="10" height="22" rx="3" fill="{c}"/>'
    kx, ky = cx + 64, cy + 2
    out += (f'<circle cx="{n(kx)}" cy="{n(ky)}" r="20" fill="{CELL}" stroke="{c}" stroke-width="1.6"/>'
            f'<path class="q1k" style="transform-origin:{n(kx)}px {n(ky)}px" d="M{n(kx)} {n(ky - 4)}V{n(ky - 16)}" stroke="#ffffff" stroke-width="3" stroke-linecap="round"/>')
    css = (".q1h{animation:q1h 1.2s ease-in-out infinite}" + _css("q1h", "0%,100%{stroke-opacity:.55}50%{stroke-opacity:1}")
           + ".q1b{transform-box:fill-box;transform-origin:50% 100%;animation:q1b 3s ease-in-out infinite}"
           + _css("q1b", "0%,100%{transform:scaleY(.2)}50%{transform:scaleY(1)}")
           + ".q1k{animation:q1k 3s ease-in-out infinite}" + _css("q1k", "0%,100%{transform:rotate(-130deg)}50%{transform:rotate(130deg)}"))
    return out, css


def _solo(cx: float, cy: float, c: str):
    """Hold MUTE and hit a pad: that track is soloed, the others dim."""
    out = (f'<rect x="{n(cx - 90)}" y="{n(cy - 13)}" width="50" height="26" rx="8" fill="{IRIS}" fill-opacity=".85"/>'
           f'{text(LABEL, "MUTE", 10, cx - 65, cy + 4, "#041419", "middle", .6)}'
           f'<rect class="q2m" x="{n(cx - 93)}" y="{n(cy - 16)}" width="56" height="32" rx="11" fill="none" stroke="{IRIS}" stroke-width="1.5"/>')
    for r in range(2):
        for k in range(4):
            x, y = cx - 22 + k * 29, cy - 24 + r * 26
            solo = (r, k) == (0, 2)
            attr = 'class="q2s"' if solo else 'opacity=".55"'
            fill = c if solo else "#0e3a47"
            out += f'<rect x="{n(x)}" y="{n(y)}" width="24" height="20" rx="5" fill="{fill}" {attr}/>'
    css = (".q2s{animation:q2s 1.6s ease-in-out infinite}" + _css("q2s", "0%,100%{opacity:.5}50%{opacity:1}")
           + ".q2m{animation:q2m 1.6s ease-out infinite}" + _css("q2m", "0%{opacity:.9}70%,100%{opacity:0}"))
    return out, css


def _draw(cx: float, cy: float, c: str):
    """MOTION: draw a lane's values with a finger."""
    out = f'<rect x="{n(cx - 90)}" y="{n(cy - 26)}" width="180" height="46" rx="8" fill="{DARK}" stroke="{LINE}"/>'
    cnt, D = 15, 5.0
    for i in range(cnt):
        h = 8 + 30 * (0.5 + 0.5 * math.sin(i / cnt * math.tau * 1.15 - .6)) ** 1.2
        x = cx - 84 + i * 11.4
        out += (f'<rect class="q3b" style="animation-delay:{n(i * .16)}s" x="{n(x)}" y="{n(cy + 16 - h)}" width="8" height="{n(h)}" rx="2" fill="{c}"/>')
    out += f'<circle class="q3f" cx="{n(cx - 80)}" cy="{n(cy + 27)}" r="6" fill="#ffffff"/>'
    span = 14 * 11.4
    css = (f".q3b{{opacity:.12;animation:q3b {n(D)}s linear infinite}}" + _css("q3b", "0%{opacity:.12}2%,74%{opacity:1}86%,100%{opacity:.12}")
           + f".q3f{{animation:q3f {n(D)}s linear infinite}}"
           + _css("q3f", f"0%{{transform:translateX(0);opacity:1}}{n(14 * .16 / D * 100 + 2)}%{{transform:translateX({n(span)}px);opacity:1}}"
                         f"{n(14 * .16 / D * 100 + 10)}%,100%{{transform:translateX({n(span)}px);opacity:0}}"))
    return out, css


def _lfo(cx: float, cy: float, c: str, uid: str):
    """LFO SYNC gains two longer cycles: 256 and 512 steps."""
    period, amp = 116.0, 17.0
    pts = " ".join(f"{n(cx - 90 + i * 4)},{n(cy - amp * math.sin(i * 4 / period * math.tau))}" for i in range(0, 61 + 29))
    out = (f'<clipPath id="{uid}"><rect x="{n(cx - 90)}" y="{n(cy - 28)}" width="122" height="56"/></clipPath>'
           f'<path d="M{n(cx - 90)} {n(cy)}H{n(cx + 32)}" stroke="{LINE}"/>'
           f'<g clip-path="url(#{uid})"><polyline class="q4w" points="{pts}" fill="none" stroke="{c}" stroke-width="2.5" stroke-linejoin="round"/></g>')
    for j, lab in enumerate(("256", "512")):
        y = cy - 25 + j * 28
        out += (f'<g class="q4p" style="animation-delay:{n(j * 2)}s"><rect x="{n(cx + 44)}" y="{n(y)}" width="46" height="22" rx="11" fill="{c}"/>'
                f'{text(LABEL, lab, 11, cx + 67, y + 15, "#041419", "middle", .6)}</g>'
                f'<rect x="{n(cx + 44)}" y="{n(y)}" width="46" height="22" rx="11" fill="none" stroke="{c}" stroke-width="1.2"/>')
    css = (".q4w{animation:q4w 6s linear infinite}" + _css("q4w", f"to{{transform:translateX(-{n(period)}px)}}")
           + ".q4p{opacity:.18;animation:q4p 4s steps(1,end) infinite}" + _css("q4p", "0%{opacity:1}50%,100%{opacity:.18}"))
    return out, css


def _late(cx: float, cy: float, c: str):
    """Slice 1's START can move later, past silence or a count-in."""
    rnd = random.Random(5)
    out = f'<rect x="{n(cx - 90)}" y="{n(cy - 26)}" width="180" height="52" rx="8" fill="{DARK}" stroke="{LINE}"/>'
    for i in range(22):
        h = rnd.uniform(1.5, 3) if i < 7 else rnd.uniform(10, 40)
        out += f'<rect x="{n(cx - 85 + i * 7.8)}" y="{n(cy - h / 2)}" width="5" height="{n(h)}" rx="1.5" fill="#ffffff" fill-opacity=".85"/>'
    skip = 7 * 7.8 - 1
    out += (f'<rect class="q5s" x="{n(cx - 89)}" y="{n(cy - 25)}" width="{n(skip + 4)}" height="50" rx="7" fill="#01070a" fill-opacity=".72"/>'
            f'<g class="q5m"><path d="M{n(cx - 85)} {n(cy - 30)}V{n(cy + 30)}" stroke="{c}" stroke-width="2.5"/>'
            f'<path d="M{n(cx - 85)} {n(cy - 30)}h12l-4 5 4 5h-12z" fill="{c}"/></g>')
    css = (".q5m{animation:q5m 4.5s ease-in-out infinite}"
           + _css("q5m", f"0%,14%{{transform:translateX(0)}}50%,86%{{transform:translateX({n(skip)}px)}}100%{{transform:translateX(0)}}")
           + ".q5s{transform-box:fill-box;transform-origin:0 50%;animation:q5s 4.5s ease-in-out infinite}"
           + _css("q5s", "0%,14%{transform:scaleX(0)}50%,86%{transform:scaleX(1)}100%{transform:scaleX(0)}"))
    return out, css


def _tape(cx: float, cy: float, c: str):
    """DELAY in TAPE mode: the echo bends in pitch and each repeat gets darker."""
    out = f'<path d="M{n(cx - 68)} {n(cy - 18)}H{n(cx - 22)}" stroke="{c}" stroke-width="2"/>'
    for rx_ in (cx - 68, cx - 22):
        spokes = "".join(f'M{n(rx_)} {n(cy)}L{n(rx_ + 13 * math.cos(a))} {n(cy + 13 * math.sin(a))}' for a in (0, math.tau / 3, 2 * math.tau / 3))
        out += (f'<circle cx="{n(rx_)}" cy="{n(cy)}" r="18" fill="{CELL}" stroke="{c}" stroke-width="1.6"/>'
                f'<path class="q6r" style="transform-origin:{n(rx_)}px {n(cy)}px" d="{spokes}" stroke="{c}" stroke-width="2.5" stroke-linecap="round"/>'
                f'<circle cx="{n(rx_)}" cy="{n(cy)}" r="3.5" fill="#ffffff"/>')
    shades = ["#3fe0b0", "#35bd96", "#2b997b", "#217661", "#185646"]
    for i, hgt in enumerate((44, 34, 25, 17, 11)):
        out += (f'<rect class="q6e" style="animation-delay:{n(i * .28)}s" x="{n(cx + 12 + i * 16)}" y="{n(cy + 20 - hgt)}" width="10" height="{hgt}" rx="3" fill="{shades[i]}"/>')
    css = (".q6r{animation:q6r 2.4s linear infinite}" + _css("q6r", "to{transform:rotate(360deg)}")
           + ".q6e{opacity:.3;animation:q6e 2.2s ease-out infinite}" + _css("q6e", "0%{opacity:1}45%,100%{opacity:.3}"))
    return out, css


def _eq(cx: float, cy: float, c: str):
    """Touch-draggable band handles on 2 BAND EQ, PARAM EQ and CHANNEL EQ."""
    bell = (f"M{n(cx - 56)} {n(cy)}C{n(cx - 24)} {n(cy)} {n(cx - 22)} {n(cy - 24)} {n(cx)} {n(cy - 24)}"
            f"C{n(cx + 22)} {n(cy - 24)} {n(cx + 24)} {n(cy)} {n(cx + 56)} {n(cy)}")
    out = (f'<rect x="{n(cx - 90)}" y="{n(cy - 30)}" width="180" height="60" rx="8" fill="{DARK}" stroke="{LINE}"/>'
           f'<path d="M{n(cx - 86)} {n(cy)}H{n(cx + 86)}" stroke="{LINE}" stroke-dasharray="3 4"/>'
           f'<g class="q7c" style="transform-origin:{n(cx)}px {n(cy)}px"><path d="{bell}Z" fill="{c}" fill-opacity=".16"/>'
           f'<path d="{bell}" fill="none" stroke="{c}" stroke-width="2.5" stroke-linecap="round"/></g>'
           f'<g class="q7h"><circle cx="{n(cx)}" cy="{n(cy - 24)}" r="11" fill="none" stroke="#ffffff" stroke-opacity=".55" stroke-width="1.5"/>'
           f'<circle cx="{n(cx)}" cy="{n(cy - 24)}" r="5.5" fill="#ffffff"/></g>')
    css = (".q7c{animation:q7c 4.4s ease-in-out infinite}"
           + _css("q7c", "0%,14%,86%,100%{transform:translateX(-20px) scaleY(1)}42%,58%{transform:translateX(20px) scaleY(-1)}")
           + ".q7h{animation:q7h 4.4s ease-in-out infinite}"
           + _css("q7h", "0%,14%,86%,100%{transform:translate(-20px,0)}42%,58%{transform:translate(20px,48px)}"))
    return out, css


def _zones(cx: float, cy: float, c: str):
    """Touch-strip REPEAT ZONES: four rates, six with triplets, or eight."""
    x0, w, y0, h = cx - 90, 180, cy - 6, 24
    out = f'<rect x="{n(x0)}" y="{n(y0)}" width="{w}" height="{h}" rx="8" fill="{DARK}" stroke="{LINE}"/>'
    for k, cnt in enumerate((4, 6, 8)):
        g = ""
        for i in range(cnt):
            zx = x0 + 3 + i * (w - 6) / cnt
            g += (f'<rect x="{n(zx + 1.5)}" y="{n(y0 + 3)}" width="{n((w - 6) / cnt - 3)}" height="{h - 6}" rx="4" fill="{c}" '
                  f'fill-opacity="{n(.22 + .6 * (i + 1) / cnt)}"/>')
        g += text(LABEL, f"{cnt} RATES", 11, cx, cy - 16, c, "middle", 1.2)
        out += f'<g class="q8 q8{k}">{g}</g>'
    out += f'<circle class="q8f" cx="{n(x0 + 16)}" cy="{n(y0 + h / 2)}" r="7" fill="#ffffff" stroke="#041419" stroke-width="1.5"/>'
    css = (".q8{animation-duration:6s;animation-timing-function:steps(1,end);animation-iteration-count:infinite}.q81,.q82{opacity:0}"
           ".q80{animation-name:q80}.q81{animation-name:q81}.q82{animation-name:q82}"
           + _css("q80", "0%{opacity:1}33.3%,100%{opacity:0}") + _css("q81", "0%{opacity:0}33.3%{opacity:1}66.6%,100%{opacity:0}")
           + _css("q82", "0%,66.5%{opacity:0}66.6%,100%{opacity:1}")
           + ".q8f{animation:q8f 3s ease-in-out infinite}" + _css("q8f", f"0%,100%{{transform:translateX(0)}}50%{{transform:translateX({w - 32}px)}}"))
    return out, css


def _phones(cx: float, cy: float, c: str):
    """PREVIEW MONITOR: HEADPHONES keeps the browser preview off MAIN."""
    hx, sx = cx - 44, cx + 46
    out = (f'<path d="M{n(hx - 20)} {n(cy + 4)}A20 20 0 0 1 {n(hx + 20)} {n(cy + 4)}" fill="none" stroke="{c}" stroke-width="3" stroke-linecap="round"/>'
           f'<rect class="q9c" x="{n(hx - 26)}" y="{n(cy + 2)}" width="11" height="20" rx="4" fill="{c}"/>'
           f'<rect class="q9c" x="{n(hx + 15)}" y="{n(cy + 2)}" width="11" height="20" rx="4" fill="{c}"/>'
           f'<path class="q9a" d="M{n(hx - 33)} {n(cy + 5)}q-6 7 0 14M{n(hx + 33)} {n(cy + 5)}q6 7 0 14" fill="none" stroke="{c}" stroke-width="2" stroke-linecap="round"/>'
           f'{text(LABEL, "PHONES", 9, hx, cy - 22, c, "middle", 1)}'
           f'<path d="M{n(sx - 16)} {n(cy + 4)}h8l10-9v28l-10-9h-8z" fill="none" stroke="{STOCK}" stroke-width="2" stroke-linejoin="round"/>'
           f'<path d="M{n(sx + 8)} {n(cy + 3)}q7 6 0 12" fill="none" stroke="{STOCK}" stroke-width="2" stroke-linecap="round" opacity=".5"/>'
           f'<path d="M{n(sx - 22)} {n(cy + 26)}L{n(sx + 18)} {n(cy - 8)}" stroke="{IRIS}" stroke-width="2.5" stroke-linecap="round"/>'
           f'{text(LABEL, "MAIN", 9, sx - 2, cy - 22, STOCK, "middle", 1)}')
    css = (".q9c{animation:q9c .9s ease-in-out infinite}" + _css("q9c", "0%,100%{opacity:.6}50%{opacity:1}")
           + ".q9a{animation:q9a .9s ease-out infinite}" + _css("q9a", "0%{opacity:.9}100%{opacity:0}"))
    return out, css


def _trash(cx: float, cy: float, c: str):
    """Files go to a Trash and can be put back."""
    bx = cx + 50
    out = (f'<path d="M{n(bx - 17)} {n(cy - 12)}h34l-4 36h-26z" fill="{CELL}" stroke="{c}" stroke-width="1.8" stroke-linejoin="round"/>'
           f'<path d="M{n(bx - 22)} {n(cy - 16)}h44M{n(bx - 6)} {n(cy - 16)}v-5h12v5" fill="none" stroke="{c}" stroke-width="1.8" stroke-linecap="round"/>'
           f'<path d="M{n(bx - 7)} {n(cy - 5)}v22M{n(bx)} {n(cy - 5)}v22M{n(bx + 7)} {n(cy - 5)}v22" stroke="{c}" stroke-opacity=".5" stroke-width="1.4"/>'
           f'<path class="q10a" d="M{n(cx + 18)} {n(cy - 24)}q-34 -14 -62 6m0 0l1 -9m-1 9l9 1" fill="none" stroke="{LIME}" stroke-width="2" stroke-linecap="round"/>'
           f'<g class="q10f"><path d="M{n(cx - 74)} {n(cy - 14)}h16l8 8v22h-24z" fill="#ffffff" fill-opacity=".92"/>'
           f'<path d="M{n(cx - 58)} {n(cy - 14)}v8h8" fill="none" stroke="#041419" stroke-width="1.4"/>'
           f'<path d="M{n(cx - 69)} {n(cy + 2)}h14M{n(cx - 69)} {n(cy + 8)}h10" stroke="#041419" stroke-width="1.6" stroke-linecap="round"/></g>')
    css = (".q10f{animation:q10f 5s ease-in-out infinite}"
           + _css("q10f", "0%,16%{transform:translate(0,0);opacity:1}34%,52%{transform:translate(112px,6px);opacity:0}"
                          "53%{transform:translate(112px,6px);opacity:0}72%,100%{transform:translate(0,0);opacity:1}")
           + ".q10a{opacity:0;animation:q10a 5s linear infinite}" + _css("q10a", "0%,50%{opacity:0}58%,74%{opacity:1}84%,100%{opacity:0}"))
    return out, css


def _twotone(cx: float, cy: float, c: str):
    """WAVEFORM STYLE: TWO TONE draws peaks in a muted tone and loudness in a strong one."""
    rnd = random.Random(12)
    out = f'<rect x="{n(cx - 90)}" y="{n(cy - 28)}" width="180" height="56" rx="8" fill="{DARK}" stroke="{LINE}"/>'
    for i in range(29):
        env = .35 + .65 * abs(math.sin(i / 29 * math.pi * 3))
        peak = 46 * env * rnd.uniform(.7, 1)
        rms = peak * rnd.uniform(.38, .6)
        x = cx - 86 + i * 6
        out += (f'<rect x="{n(x)}" y="{n(cy - peak / 2)}" width="4" height="{n(peak)}" rx="1.5" fill="#2f7f93"/>'
                f'<rect x="{n(x)}" y="{n(cy - rms / 2)}" width="4" height="{n(rms)}" rx="1.5" fill="{c}"/>')
    out += f'<path class="q11p" d="M{n(cx - 86)} {n(cy - 26)}V{n(cy + 26)}" stroke="#ffffff" stroke-width="2"/>'
    css = ".q11p{animation:q11p 3.6s linear infinite}" + _css("q11p", "from{transform:translateX(0)}to{transform:translateX(172px)}")
    return out, css


def _temp(cx: float, cy: float, c: str):
    """CPU TEMP shows the processor temperature in the status row."""
    out = (f'<rect x="{n(cx - 90)}" y="{n(cy - 16)}" width="180" height="32" rx="10" fill="{DARK}" stroke="{LINE}"/>'
           f'<rect x="{n(cx - 78)}" y="{n(cy - 8)}" width="16" height="16" rx="3" fill="none" stroke="{c}" stroke-width="1.6"/>'
           f'<path d="M{n(cx - 74)} {n(cy - 12)}v4M{n(cx - 66)} {n(cy - 12)}v4M{n(cx - 74)} {n(cy + 8)}v4M{n(cx - 66)} {n(cy + 8)}v4'
           f'M{n(cx - 82)} {n(cy - 4)}h4M{n(cx - 82)} {n(cy + 4)}h4M{n(cx - 62)} {n(cy - 4)}h4M{n(cx - 62)} {n(cy + 4)}h4" stroke="{c}" stroke-width="1.4"/>'
           f'{text(LABEL, "CPU TEMP", 10, cx - 50, cy + 4, TEXT, spacing=1)}')
    for i in range(6):
        x = cx + 26 + i * 10
        hot = [LIME, LIME, MINT, MINT, IRIS, IRIS][i]
        out += (f'<rect x="{n(x)}" y="{n(cy - 8)}" width="7" height="16" rx="2" fill="{hot}" fill-opacity=".16"/>'
                f'<rect class="q12s" style="animation-delay:{n(i * .35)}s" x="{n(x)}" y="{n(cy - 8)}" width="7" height="16" rx="2" fill="{hot}"/>')
    css = ".q12s{opacity:0;animation:q12s 5s ease-in-out infinite}" + _css("q12s", "0%{opacity:0}8%,46%{opacity:1}58%,100%{opacity:0}")
    return out, css


TILES = [
    ("LOCK MANY STEPS", "Hold steps, turn one knob.", _steps, LIME),
    ("PAD SOLO", "Hold MUTE and hit a pad.", _solo, LIME),
    ("DRAW MOTION", "Draw a lane with a finger.", _draw, IRIS),
    ("LFO SYNC 256 + 512", "Two longer synced cycles.", _lfo, AQUA),
    ("LATE SLICE 1", "Skip silence or a count-in.", _late, LIME),
    ("TAPE DELAY", "Echoes bend and get darker.", _tape, MINT),
    ("DRAG THE EQ", "Touch the curve to shape it.", _eq, LIME),
    ("REPEAT ZONES", "Four, six or eight rates.", _zones, IRIS),
    ("PHONES PREVIEW", "Audition away from MAIN.", _phones, AQUA),
    ("TRASH + PUT BACK", "A deleted file can return.", _trash, SKY),
    ("TWO TONE", "Peaks and loudness apart.", _twotone, AQUA),
    ("CPU TEMP", "Shown in the status row.", _temp, MINT),
]


def smallchanges() -> str:
    x0, tw, gx, y0, th, gy = 44, 209, 12, 82, 124, 10
    body, css = "", ""
    for i, (label, cap, draw, colour) in enumerate(TILES):
        r, c = divmod(i, 4)
        x, y = x0 + c * (tw + gx), y0 + r * (th + gy)
        cx, cy = x + tw / 2, y + 44
        art, k = draw(cx, cy, colour, f"qclip{i}") if draw is _lfo else draw(cx, cy, colour)
        assert LABEL.measure(label, 11, 1.2) <= tw - 26, label
        assert BODY_R.measure(cap, 14) <= tw - 26, cap
        body += (glass(x, y, tw, th, 14) + art
                 + text(LABEL, label, 11, x + 14, y + th - 28, colour, spacing=1.2)
                 + text(BODY_R, cap, 14, x + 14, y + th - 11, MUTED))
        css += k
    return frame(960, 540, "MORE", "Smaller changes", "Twelve of the small things DriftOS adds. The list below has more.", body, css,
                 desc="Twelve small animated tiles: several held steps taking one knob's lock, a soloed pad, a motion lane being drawn, "
                      "a slow LFO wave beside 256 and 512, a start marker moving past silence, tape reels with fading echoes, an EQ "
                      "curve dragged by a handle, a touch strip with four, six and eight zones, headphones beside a crossed-out "
                      "speaker, a file going to a bin and coming back, a two-tone waveform, and a temperature meter.")


def divider() -> str:
    """A thin liquid rule with a travelling glint, for the GitHub page between chapters."""
    w, h = 960, 28
    glints = star(0, h / 2, 9, cls="dv", fill="#ffffff") + star(0, h / 2, 5, cls="dv dv2", fill=LIME)
    css = (".dv{animation:dv 9s linear infinite}.dv2{animation-delay:-4.5s}"
           + _css("dv", f"0%{{transform:translateX(40px);opacity:0}}8%{{opacity:1}}92%{{opacity:1}}100%{{transform:translateX({w - 40}px);opacity:0}}")
           + "@media (prefers-reduced-motion:reduce){*{animation:none!important}.dv{opacity:0}}")
    wave = f"M0 {n(h / 2)}" + "".join(f"q30 {-5 if i % 2 else 5} 60 0" for i in range(w // 60))
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="presentation">
<defs><linearGradient id="h" x1="0" y1="0" x2="1" y2="0">
<stop offset="0" stop-color="{AQUA}" stop-opacity="0"/><stop offset=".14" stop-color="#b6f4ff"/><stop offset=".45" stop-color="{AQUA}"/>
<stop offset=".72" stop-color="{MINT}"/><stop offset=".9" stop-color="{LIME}"/><stop offset="1" stop-color="{LIME}" stop-opacity="0"/>
</linearGradient></defs>
<style>{css}</style>
<path d="{wave}" fill="none" stroke="url(#h)" stroke-width="1.5"/>
{glints}
</svg>
"""


JOBS = {"small-changes.svg": smallchanges, "divider.svg": divider}
