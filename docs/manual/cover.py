"""Original vector artwork for the cover. Coordinates are in PDF points."""
from math import exp, pi, sin
from reportlab.lib.colors import Color, HexColor, white
from reportlab.pdfbase.pdfmetrics import stringWidth

# Pad 1 is the front left corner. The rows follow the Classic HOME grid.
SPECTRUM = tuple(map(HexColor, (
    '#ff5245', '#ff6a2a', '#ff8e17', '#ffae20',
    '#ffcc34', '#ffe641', '#bde842', '#2de585',
    '#03dbbc', '#22d2df', '#30a8fd', '#677aff',
    '#906aff', '#ce5cec', '#fe59bd', '#ff4372',
)))
NIGHT = HexColor('#0a101b')
ICE = HexColor('#b9cfdb')


def mix(a, b, amount):
    return Color(*(x + (y-x)*amount for x, y in zip(a.rgb(), b.rgb())))


def tracked(c, x, y, words, font, size, spacing, color=white, right=False):
    if right:
        x -= stringWidth(words, font, size) + (len(words)-1)*spacing
    t = c.beginText(x, y)
    t.setFont(font, size)
    t.setCharSpace(spacing)
    t.setFillColor(color)
    t.textOut(words)
    t.setCharSpace(0)
    c.drawText(t)


def wave(c, index, tint):
    """A little stack of displaced oscillograms on each playing surface."""
    c.setLineCap(1)
    c.setLineWidth(.86)
    for strand in range(15):
        p = c.beginPath()
        v = strand/14
        for point in range(101):
            u = point/100
            a = u*2*pi
            phase = (index % 4)*.35 + index*.51 + v*1.25
            curve = .64*sin(a*(1 + .25*(index % 4)) - phase)
            curve += .36*sin(a*(2.5 + index//4) + phase)
            z = sin(pi*u)**1.1 * curve
            x = 7 + u*86
            y = 33 + v*27 + z*29
            (p.moveTo if point == 0 else p.lineTo)(x, y)
        c.setStrokeColor(mix(tint, white, .15+.72*v))
        c.drawPath(p)


def pad(c, x, y, index):
    tint = SPECTRUM[index]
    dark = mix(NIGHT, tint, .24)
    # Draw in the instrument plane, with an offset for the raised edge.
    c.saveState()
    c.translate(x, y)
    c.transform(.824, -.315, .522, .515, 0, 0)
    for level in range(14, -1, -1):
        c.setFillColor(mix(dark, tint, .19+.48*exp(-level/6)))
        c.roundRect(.89*level, -1.40*level, 100, 100, 9, fill=1, stroke=0)
    c.setFillColor(tint)
    c.setStrokeColor(mix(tint, white, .58))
    c.setLineWidth(1.15)
    c.roundRect(0, 0, 100, 100, 9, fill=1, stroke=1)
    c.setFillColor(dark)
    c.roundRect(2, 2, 96, 96, 7.5, fill=1, stroke=0)
    c.saveState()
    p = c.beginPath()
    p.roundRect(3, 3, 94, 94, 7)
    c.clipPath(p, stroke=0, fill=0)
    c.linearGradient(15, 2, 85, 96, [mix(NIGHT,tint,.57), dark, mix(NIGHT,tint,.13)])
    c.restoreState()
    wave(c, index, tint)
    tracked(c, 10, 80, f'{index+1:02d}', 'Mono', 11.6, .35, mix(tint, white, .62))
    c.restoreState()


def cover(c, revision):
    c.bookmarkPage("cover")
    c.setFillColor(NIGHT)
    c.rect(0, 0, 612, 792, fill=1, stroke=0)
    c.radialGradient(331, 328, 335, [HexColor('#203349'), NIGHT])
    tracked(c, 47, 738, "TORAIZ SP-16", 'InterBold', 11.4, 1.3, ICE)
    tracked(c, 565, 738, "SAMPLER & GROOVEBOX", "Mono", 10.5, .68, ICE, True)
    c.setLineWidth(.6)
    c.setStrokeColor(HexColor('#425363'))
    c.line(47, 719, 565, 719)
    tracked(c, 39, 610, "Drif", "InterBold", 121, -4.9)
    # Give the neighbouring crossbars room without loosening the whole word.
    tracked(c, 39+stringWidth("Drif", "InterBold", 121)-13.2, 610, "tOS", "InterBold", 121, -4.9)
    tracked(c, 45, 562, "User Manual", "InterLight", 36, -.9, ICE)
    c.saveState()
    c.translate(306, 326)
    c.scale(.882, .882)
    for r in range(3, -1, -1):
        for col in range(4):
            u, v = col*115-222.5, r*115-222.5
            pad(c, .824*u+.522*v, -.315*u+.515*v, r*4+col)
    c.restoreState()
    c.line(47, 85, 565, 85)
    tracked(c, 47, 55, "0.0.8-fix2  /  RELEASE EDITION", "Mono", 10.25, .48, ICE)
    tracked(c, 565, 55, "BUILD  /  "+revision[:8], "Mono", 10.25, .48, ICE, True)
    c.showPage()
