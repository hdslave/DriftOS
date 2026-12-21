"""Teaching figures. Each one uses a 510 x 116 point design grid."""
import math
from reportlab.lib.colors import HexColor, white

DARK, MUTED = map(HexColor, ("#16283E", "#435D73"))
BLUE, PALE = map(HexColor, ("#02687F", "#DDECF0"))
RED, BLUSH = map(HexColor, ("#B63A2A", "#F9E2D9"))
LINE, PAGE = map(HexColor, ("#B8CAD3", "#F5F8FA"))


def label(c, value, x, y, size=10, color=DARK, font="InterMedium", mid=False):
    c.setFillColor(color)
    c.setFont(font, size)
    (c.drawCentredString if mid else c.drawString)(x, y, value)


def box(c, x, y, w, h, fill, radius=3):
    c.setFillColor(fill)
    c.roundRect(x, y, w, h, radius, fill=1, stroke=0)


def line(c, x, y, end_x, end_y, color=LINE, width=.8):
    c.setStrokeColor(color)
    c.setLineWidth(width)
    c.line(x, y, end_x, end_y)


def arrow(c, x, y, end, color=BLUE):
    tail = end - (4 if end > x else -4)
    for a, b in [(x,y), (tail,y+3), (tail,y-3)]:
        line(c, a, b, end, y, color, 1.1)


def curve(c, points, color):
    p = c.beginPath()
    p.moveTo(*points[0])
    for x, y in points[1:]:
        p.lineTo(x, y)
    c.setStrokeColor(color)
    c.setLineWidth(2)
    c.drawPath(p)
    for x, y in points:
        c.setFillColor(color)
        c.circle(x, y, 2.6, fill=1, stroke=0)


def envelope(c):
    points = [(33,34), (108,90), (202,90), (300,61), (392,61), (477,34)]
    for a, b, word in zip(points, points[1:], ("Attack", "Hold", "Decay", "Sustain", "Release")):
        line(c, b[0], 30, *b)
        label(c, word, (a[0]+b[0])/2, 13, 10.4, MUTED, mid=True)
    line(c, 33, 34, 477, 34)
    curve(c, points, RED)
    label(c, "Level", 22, 92, 10, BLUE)
    label(c, "Time  →", 436, 92, 10, BLUE)


def waveform(c):
    box(c, 202, 30, 219, 56, PALE, 0)
    line(c, 26, 58, 483, 58)
    for k in range(447):
        t = k/446
        a = math.sin(16*t)**2*.26 + .72
        envelope = min(1, 14*t)*(.45+.55*math.exp(-4*t))
        level = 32*envelope*a*(.54+.23*math.cos(k*2.13)+.23*math.cos(k*.73))
        line(c, 31+k, 58-level, 31+k, 58+level, BLUE, .85)
    for x, title in [(55,"S   Start"), (202,"L   Loop start"), (421,"E   End")]:
        line(c, x, 29, x, 87, RED, 1.5)
        label(c, title, x, 94, 10.2, RED, "InterBold", True)
    arrow(c, 416, 20, 354)
    arrow(c, 270, 20, 207)
    label(c, "Repeat", 312, 16, 10, BLUE, mid=True)


def grid(c, name):
    if name == "beat":
        rows = [("Kick", (1,5,9,13)), ("Snare", (5,13)), ("Hi-hat", (3,7,11,15))]
    else:
        rows = [("16 steps", (1,5,9,13)), ("12 steps", (1,4,7,10,13,16))]
    for step in range(1, 17):
        x = 97+(step-1)*24.8
        label(c, str(step), x+10, 92, 9, DARK, "Mono", True)
        for row, (title, hits) in enumerate(rows):
            y = 65-24*row
            if step == 1:
                label(c, title, 20, y+4, 10.5, DARK, "InterBold")
            fill = PALE
            if step in hits:
                fill = RED if name == "beat" or row == 0 else BLUE
            box(c, x, y, 20, 17, fill, 2)
            if step in hits:
                box(c, x+8, y+6.5, 4, 4, white, 2)
    if name == "poly":
        line(c, 392, 36, 392, 62, BLUE, 1.4)
        label(c, "Step 1 returns", 441, 19, 10, BLUE, mid=True)
        label(c, "Both tracks advance at the same rate.", 20, 19, 10.1, MUTED)


def pads(c):
    for i in range(16):
        x, y = 22+(i%4)*27, 15+(i//4)*22
        box(c, x, y, 23, 18, BLUE if i < 4 else PALE)
        label(c, str(i+1), x+11.5, y+5.3, 9, white if i < 4 else DARK, "Mono", True)
    label(c, "Pads", 145, 69, 13, DARK, "InterBold")
    label(c, "1 is at the lower left.", 145, 50, 10.1, MUTED)
    for i in range(16):
        box(c, 279+13.15*i, 45, 10.5, 23, RED if i%4 == 0 else LINE, 2)
    label(c, "Step keys", 279, 81, 13, DARK, "InterBold")
    label(c, "Read 1 to 16 from left to right.", 279, 24, 10.1, MUTED)


def parallel(c, name):
    rows = {
        "inputs": [("LINE IN L","Track 12","Mono take A"), ("LINE IN R","Track 13","Mono take B")],
        "midipath": [("Press a pad","DriftOS MIDI OUT","Synth MIDI IN"),
                     ("Synth AUDIO OUT","DriftOS AUDIO IN","Monitor the return")],
        "external": [("External Synth track","MIDI output","Synth MIDI IN"),
                     ("Synth AUDIO OUT","SP-16 INPUT","Track AUDIO IN")],
        "learn": [("Fader 1","First CC number","Track 1 volume"),
                  ("Fader 2","Second CC number","Track 2 volume")],
        "strip": [("Hold MODE","Turn a control","Assign or remove"),
                  ("Hold MODE","Release without turning","Edit the bank")],
        "signal": [("Track","Output assignment","Master or direct out"),
                   ("Track","Send amount","Send FX and return")],
    }[name]
    for row, messages in enumerate(rows):
        y = 65-row*48
        for col, msg in enumerate(messages):
            x = 15+165*col
            box(c, x, y, 150, 34, PALE if row == 0 else BLUSH)
            label(c, msg, x+75, y+13, 10.4, DARK, "InterMedium", True)
            if col < 2:
                arrow(c, x+152, y+17, x+163)


def model(c):
    # Show both branches of a project and both contents of a scene.
    for y in (35, 81):
        line(c, 142, 58, 142, y, BLUE)
        arrow(c, 142, y, 175)
    line(c, 119, 58, 142, 58, BLUE)
    for x,y,w,txt in [(18,40,101,"Project"), (180,65,127,"Scene"),
                      (180,19,127,"Arrangement"), (343,65,149,"16 tracks, 16 patterns"),
                      (343,19,149,"Scene and pattern order")]:
        box(c, x, y, w, 33, BLUE if x == 18 else PALE if y > 50 else BLUSH)
        label(c, txt, x+w/2, y+12.5, 10.4, white if x == 18 else DARK, "InterMedium", True)
    for y in (35,81):
        arrow(c, 312, y, 338)


def song(c):
    for i in range(8):
        x = 23+i*58.5
        label(c, f"Bar {i+1}", x+27, 89, 9.7, MUTED, mid=True)
        fill = RED if 4 <= i < 6 else BLUE
        box(c, x, 48, 54, 31, fill)
        label(c, "P2" if fill == RED else "P1", x+27, 59, 11.5, white, "InterBold", True)
    for x, w, title in [(23,229.5,"Row 1    /    4 plays"), (257,112.5,"Row 2    /    2 plays"),
                        (374,112.5,"Row 3    /    2 plays")]:
        line(c, x, 39, x+w, 39, MUTED)
        label(c, title, x+w/2, 19, 10, DARK, mid=True)


def music_examples(c, name):
    title, cols, rows = {
        "sliceorder": ("Step", ["1","5","9","13"],
                       [("Before",["Slice 1","Slice 2","Slice 3","Slice 4"]),
                        ("One result",["Slice 1","Slice 4","Slice 2","Slice 3"])]),
        "octave": ("MIDI note", ["57","60","64"],
                   [("DriftOS",["A4","C5","E5"]), ("C4 convention",["A3","C4","E4"])]),
        "chord": ("Chord", ["Root","Third","Fifth"],
                  [("A minor",["A4","C5","E5"]), ("Up 2 semitones",["B4","D5","F#5"])]),
        "crossfade": ("Position", ["A","Centre","B"],
                      [("Group A",["Full","Full","Silent"]), ("Group B",["Silent","Full","Full"])]),
        "clip": ("Step", ["1","5","9","13"],
                 [("Filter cutoff",["Base","Base","Base","Higher"]),
                  ("Step lock",["Off","Off","Off","On"])]),
    }[name]
    step = 365/len(cols)
    label(c, title, 20, 91, 10.2, MUTED)
    for i, nm in enumerate(cols):
        label(c, nm, 125+step*(i+.5), 91, 10.2, MUTED, mid=True)
    for j, (row, values) in enumerate(rows):
        y = 52-34*j
        label(c, row, 20, y+9, 10.9, DARK, "InterBold")
        for i, word in enumerate(values):
            x = 125+step*i
            fill = BLUSH if j else PALE
            if word in ("Off","Silent") or (name == "sliceorder" and i == 0):
                fill = white
            box(c, x+2, y, step-4, 27, fill)
            label(c, word, x+step/2, y+9, 10.6, DARK, "InterMedium", True)


def comparison(c, name):
    if name == "modenv":
        label(c, "Level", 23, 84, 10.4, BLUE, "InterBold")
        label(c, "Filter cutoff", 23, 36, 10.4, RED, "InterBold")
        curve(c, [(116,68),(123,91),(480,91)], BLUE)
        curve(c, [(116,19),(154,55),(219,55),(415,19),(480,19)], RED)
        label(c, "Attack", 121, 5, 9.1, MUTED)
        label(c, "Hold", 176, 5, 9.1, MUTED)
        label(c, "Decay", 304, 5, 9.1, MUTED)
    else:
        label(c, "Peak", 20, 82, 10.7, RED, "InterBold")
        label(c, "Loudness", 20, 34, 10.7, BLUE, "InterBold")
        for i in range(85):
            z = 5+3*math.sin(i*.52)**2+26*math.exp(-((i-26)/1.9)**2)
            box(c, 103+i*2.5, 67, 1.7, z, RED, .3)
        box(c, 103, 29, 212, 17, PALE)
        label(c, "Measurement interval", 209, 34, 9.5, BLUE, mid=True)
        label(c, "Watch the highest hit.", 338, 82, 10.4)
        label(c, "Compare whole passages.", 338, 34, 10.4)


def draw_figure(c, name, x, y, w, h):
    c.saveState()
    c.translate(x, y)
    c.scale(w/510, h/116)
    box(c, 0, 0, 510, 116, PAGE, 0)
    if name in ("pads","wave","model","env","song"):
        {"pads":pads, "wave":waveform, "model":model, "env":envelope, "song":song}[name](c)
    elif name in ("beat", "poly"):
        grid(c, name)
    elif name in ("sliceorder", "octave", "chord", "clip", "crossfade"):
        music_examples(c, name)
    elif name in ("modenv", "meters"):
        comparison(c, name)
    else:
        parallel(c, name)
    c.restoreState()
