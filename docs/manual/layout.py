#!/usr/bin/env python3
"""Lay out the editable DriftOS manual with ReportLab."""
from collections import defaultdict
from dataclasses import dataclass
from html import escape
from pathlib import Path
import re
import sys

from PIL import Image
from reportlab.lib.colors import HexColor
from reportlab.lib.styles import ParagraphStyle
from reportlab.lib.utils import ImageReader
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen.canvas import Canvas
from reportlab.platypus import Paragraph, Table, TableStyle

from cover import cover, tracked, SPECTRUM
from diagrams import draw_figure

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FONTS = ROOT / "resources/fonts"
for name, variant in [("Inter", "Regular"), ("InterBold", "SemiBold"),
                      ("InterLight", "Light"), ("InterMedium", "Medium")]:
    pdfmetrics.registerFont(TTFont(name, FONTS / f"Inter-{variant}.subset.ttf"))
pdfmetrics.registerFontFamily("Inter", normal="Inter", bold="InterBold")
pdfmetrics.registerFont(TTFont("Mono", FONTS / "JetBrainsMono-Regular.subset.ttf"))

W, H = 612, 792
M = 54
BODY = W - M * 2
RIGHT = W - M
INK, TEXT, MUTED = map(HexColor, ("#101E32", "#1B2C40", "#486075"))
LINE, WASH = map(HexColor, ("#CCD6DF", "#F2F6F8"))
LINK = HexColor("#00657D")
ACCENTS = list(map(HexColor, (
    "#AF3826", "#AF4516", "#995116", "#826216", "#477026", "#136E54", "#006E73",
    "#00638A", "#2559A4", "#5246A3", "#774398", "#973876", "#A33151",
)))
REVISION = (HERE / "REVISION").read_text().strip()
source = (HERE / "Manual.md").read_text()
pages, chapters = [], defaultdict(list)
for section in re.split(r"(?m)^# ", source)[1:]:
    chapter, body = section.split("\n", 1)
    for title, slug, content in re.findall(r"(?ms)^## (.+?) \{(\w+)\}\n(.*?)(?=^## |\Z)", body):
        pages.append((chapter, title, slug, content.strip()))
        chapters[chapter].append((title, slug))

chapter_numbers = {chapter: index for index, chapter in enumerate(chapters, 1)}
# Contents groups keep a whole chapter together in each column.
contents = [[]]
used = 0
for chapter, entries in chapters.items():
    size = len(entries) + 2
    if used + size > 37:
        contents.append([])
        used = 0
    contents[-1].append(chapter)
    used += size
toc_pages = (len(contents) + 1) // 2
page_numbers = {page[2]: toc_pages + 2 + index for index, page in enumerate(pages)}
titles = {slug: title for _, title, slug, _ in pages}
if len(titles) != len(pages):
    raise ValueError("Duplicate section ID")


toc_for = {ch: i//2 for i, column in enumerate(contents) for ch in column}
photo_ids = {slug: i+1 for i, slug in enumerate(s for _, _, s, c in pages if "![" in c)}
if len(contents) != 4:
    raise ValueError("Check the chapter split before printing the contents")


def style(size, leading, *, font="Inter", color=TEXT):
    return ParagraphStyle("manual", fontName=font, fontSize=size, leading=leading,
                          textColor=color, splitLongWords=False)


def inline(value):
    # Preserve menu paths and gestures, and keep units beside their values.
    value = escape(value, quote=False).replace(" &gt; ", " › ")
    value = re.sub(r"(?<=\w)'(?=\w)", "’", value)
    value = re.sub(r'"([^"]+)"', r'“\1”', value)
    value = re.sub(r'(?<=\d) (ms|kHz|Hz|BPM|dBFS|dB|MiB|beats?|bars?)\b', r'&nbsp;\1', value)
    value = re.sub(r'\b(SHIFT|MUTE|STOP|TRACK|HOLD|BAR) \+ ', r'\1&nbsp;+&nbsp;', value)
    value = re.sub(r"\[\[([a-z0-9]+)\]\]",
                   lambda m: f'<link href="#{m[1]}" color="#00657D">{escape(titles[m[1]])}&nbsp;(p.&nbsp;{page_numbers[m[1]]})</link>', value)
    value = re.sub(r"\[([^\]]+)\]\((https?://[^)]+)\)", r'<link href="\2" color="#00657D"><u>\1</u></link>', value)
    value = re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", value)
    return re.sub(r"`([^`]+)`", r'<font name="Mono">\1</font>', value)


def paragraph(value, st):
    # Keep a short last word with its neighbour, including after bold labels.
    markup = inline(value)
    markup = re.sub(r" (?=[^<>\s&]{1,9}$)", "&nbsp;", markup)
    return Paragraph(markup, st)


def text(canvas, value, x, y, font="Inter", size=10, color=INK, right=False):
    canvas.setFont(font, size)
    canvas.setFillColor(color)
    (canvas.drawRightString if right else canvas.drawString)(x, y, value)


def link(canvas, target, x, y, width, height):
    canvas.linkRect("", target, (x, y, x+width, y+height), relative=0, thickness=0)


def rule(canvas, x, y, width, color=LINE, weight=.55):
    canvas.setStrokeColor(color)
    canvas.setLineWidth(weight)
    canvas.line(x, y, x+width, y)


def sheet(canvas, page, chapter=None):
    n = chapter_numbers.get(chapter)
    accent = ACCENTS[n-1] if n else LINK
    # Each chapter lights one pad in the same order as the front panel.
    for i in range(16):
        canvas.setFillColor((accent if i == n-1 else LINE) if n else SPECTRUM[i])
        canvas.roundRect(M+4.6*(i%4), 747+4.6*(i//4), 3.5, 3.5, .72, fill=1, stroke=0)
    name = f"{n:02d}   /   {chapter.upper()}" if n else "TORAIZ SP-16"
    tracked(canvas, M+28, 752, name, "InterBold", 9.6, .55, accent if n else INK)
    tracked(canvas, RIGHT, 752, "DriftOS   /   User Manual", "InterMedium", 9.5, .12, MUTED, True)
    link(canvas, "cover", RIGHT-126, 745, 126, 22)
    rule(canvas, M, 735, BODY)
    rule(canvas, M, 52, BODY)
    targets = [("Contents", f"contents{toc_for.get(chapter, 0)}"),
               ("Shortcuts", "keys"), ("Glossary", "glossary"), ("Index", "indexam")]
    x = M
    for title, target in targets:
        text(canvas, title, x, 30, "InterMedium", 9.9, MUTED)
        w = pdfmetrics.stringWidth(title, "InterMedium", 9.9)
        link(canvas, target, x-5, 24, w+10, 20)
        x += w+23
    text(canvas, str(page), RIGHT, 29, "InterBold", 13, INK, True)


def leader(c, x, end, y):
    if end > x+6:
        c.saveState()
        c.setDash(.65, 2.5)
        rule(c, x, y+1.8, end-x, HexColor("#92A6B5"), .65)
        c.restoreState()


def toc(c):
    for number in range(toc_pages):
        c.bookmarkPage(f"contents{number}")
        c.addOutlineEntry(f"Contents  /  {number+1}", f"contents{number}")
        sheet(c, number+2)
        text(c, "Contents", M-2, 680, "InterBold", 37)
        tracked(c, RIGHT-171, 687, "CHAPTERS", "Mono", 9.7, .28, MUTED, True)
        for i, label in enumerate(["01 to 06", "07 to 13"]):
            x = RIGHT-155+i*84
            text(c, label, x+5, 686, "InterBold" if i == number else "Inter", 11.5,
                 LINK if i == number else MUTED)
            if i == number:
                rule(c, x, 678, 62, LINK, 1.5)
            link(c, f"contents{i}", x, 674, 70, 28)
        width = (BODY-28)/2
        for col, group in enumerate(contents[number*2:number*2+2]):
            x, y = M+col*(width+28), 634
            item_count = sum(len(chapters[ch]) for ch in group)
            spacing = min(18.4, (y-81-39*(len(group)-1)-24)/(item_count-1))
            for chapter in group:
                n = chapter_numbers[chapter]
                accent = ACCENTS[n-1]
                text(c, f"{n:02d}", x, y, "Mono", 10, accent)
                text(c, chapter, x+24, y, "InterBold", 13.3)
                link(c, chapters[chapter][0][1], x, y-5, width, 18)
                y -= 23
                for title, slug in chapters[chapter]:
                    length = pdfmetrics.stringWidth(title, "Inter", 10.3)
                    if length > width-26:
                        raise ValueError("Shorten contents entry "+title)
                    text(c, title, x, y, "Inter", 10.3, TEXT)
                    leader(c, x+length+7, x+width-25, y)
                    text(c, str(page_numbers[slug]), x+width, y, "Mono", 10.1, LINK, True)
                    link(c, slug, x, y-4, width, spacing-.5)
                    y -= spacing
                y -= 16
            if y+spacing+16 < 69:
                raise ValueError("Contents overrun")
        c.showPage()


def index(c, slug, items):
    other = "indexnz" if slug == "indexam" else "indexam"
    target = "N to Z  →" if slug == "indexam" else "←  A to M"
    text(c, target, RIGHT, 686, "InterMedium", 11.5, LINK, True)
    link(c, other, RIGHT-78, 677, 78, 24)
    text(c, "Select a page number to open that topic.", M, 648, "Inter", 12, MUTED)
    width = (BODY-30)/2
    boundary = (len(items)+1)//2 if slug == "indexam" else len(items)//2
    for i, rows in enumerate((items[:boundary], items[boundary:])):
        x, last = M+i*(width+30), None
        for j, (term, refs) in enumerate(rows):
            y = 609-j*17.9
            targets = re.findall(r"\[\[(\w+)\]\]", refs)
            if last != term[0]:
                last = term[0]
                text(c, last, x, y, "InterBold", 10, ACCENTS[-1])
            text(c, term, x+17, y, "Inter", 10.3)
            length = pdfmetrics.stringWidth(term, "Inter", 10.3)
            start = x+width-20*len(targets)+4
            if start < x+17+length+6 or y < 70:
                raise ValueError("Index overrun "+term)
            leader(c, x+17+length+5, start-4, y)
            link(c, targets[0], x+14, y-4, length+4, 16)
            for k, ref in enumerate(targets):
                right = start+16+20*k
                text(c, str(page_numbers[ref]), right, y, "Mono", 9.9, LINK, True)
                link(c, ref, right-17, y-4, 19, 16)


def sequence(content):
    """Recognize the manual's plain Markdown paragraphs, lists, tables and figures."""
    for block in re.split(r"\n\s*\n", content):
        block = block.strip()
        if block.startswith("|"):
            yield "table", [[cell.strip() for cell in row.strip().strip("|").split(" | ")]
                            for row in block.splitlines()]
        elif block.startswith("### "):
            yield "heading", block[4:]
        elif block.startswith("> "):
            yield "aside", block[2:]
        elif block.startswith("!["):
            caption, filename = re.fullmatch(r"!\[(.*)\]\((.*)\)", block).groups()
            yield "photo", (caption, filename)
        elif block.startswith("@"):
            yield "diagram", block[1:]
        elif re.match(r"1\. ", block):
            for line in block.splitlines():
                yield "step", line.split(". ", 1)
        else:
            yield "text", block

@dataclass(frozen=True)
class TypeSpec:
    body: float
    leading: float
    lead: float
    table: float
    padding: float
    gap: float


# Fixed type sizes keep the lettering and rules consistent. A large figure can
# use a side caption on reference pages without shrinking the rest of the page.
SPECS = (
    TypeSpec(12.2, 18.4, 14.5, 11.35, 9, 16),
    TypeSpec(12.2, 17.8, 14.0, 11.35, 7, 13),
    TypeSpec(11.7, 17.0, 13.5, 11.0, 6, 12),
    TypeSpec(11.3, 16.2, 13.0, 10.6, 5, 10),
    TypeSpec(11.0, 15.3, 12.6, 10.25, 4, 9),
    TypeSpec(10.7, 14.6, 12.2, 10.0, 3.5, 8),
)


def plugin_rows():
    names = {"Anvil":"Percussion synth", "Cirrus":"Granular effect and instrument",
             "Cortex Filter":"Stereo filter effect", "Echelon":"Synth and sequencer",
             "Fonic":"Monophonic drum synth", "Foundry":"808, 909 and 606 drum machine",
             "Kerf":"Monophonic subtractive synth",
             "Late Night FM":"Eight-voice, four-operator FM synth",
             "Machine":"Multi-engine synthesizer and kit", "Mist":"Eight-voice Super Saw", "MoonBass":"Kick synth",
             "Mystik":"Hand percussion",
             "Necronomicon":"Subharmonic sequencer synth",
             "Nexus":"Macro oscillator synth", "Palette":"SoundFont and SFZ player",
             "PRO1":"Mono synth with up to four voices",
             "Psychic":"Synth with two eight-step sequencers",
             "re-encode":"Rhythmic echo and beat cutter",
             "Reverie":"Pad and chord synth", "Slink":"Acid bass and sequencer",
             "Smooth Drive":"Tube and Tape saturation",
             "Spirals":"Frequency-shifting echo",
             "Zilla":"Vocal harmony and vocoder"}
    roster = (ROOT/"tools/bundled-plugins.tsv").read_text().splitlines()
    return [["Plug-in", "Version", "Sound"]] + [
        ["re:encode" if name == "re-encode" else name, ver, names[name]] for name, ver, *_ in
        (line.split("\t") for line in roster if line and not line.startswith("#"))]


def make_table(rows, slug, spec):
    label_widths = {"keys": 193, "silent": 171, "timefx": 134, "audioprefs": 155,
                    "glossary": 134, "platform": 140, "utility": 104, "midifx": 92,
                    "offset": 106, "types": 103, "pads": 85, "chance": 83, "locks": 84}
    first = label_widths.get(slug, 125)
    widths = [first, BODY-first] if len(rows[0]) == 2 else [106, 109, BODY-215]
    header = slug in {"keys", "bundle"}
    if any(len(row) != len(widths) for row in rows):
        raise ValueError("Mismatched table cells on " + slug)
    size = spec.table
    leading = size*1.4
    data = []
    for r, row in enumerate(rows):
        fields = []
        for col, cell in enumerate(row):
            if r == 0 and header:
                st = style(10.4, 14, font="InterBold", color=MUTED)
            elif col == 0:
                st = style(size-.25, leading, font="InterBold", color=INK)
            else:
                st = style(size, leading)
            fields.append(paragraph(cell, st))
        data.append(fields)
    table = Table(data, colWidths=widths)
    settings = [("VALIGN",(0,0),(-1,-1),"TOP"),
                ("LINEABOVE",(0,0),(-1,0),.8,MUTED),
                ("LINEBELOW",(0,0),(-1,-1),.5,LINE),
                ("TOPPADDING",(0,0),(-1,-1),spec.padding-.4),
                ("BOTTOMPADDING",(0,0),(-1,-1),spec.padding+.4),
                ("LEFTPADDING",(0,0),(-1,-1),4),
                ("RIGHTPADDING",(0,0),(-1,-1),4),
                ("RIGHTPADDING",(0,0),(0,-1),10)]
    if header:
        settings.append(("BACKGROUND",(0,0),(-1,0),WASH))
    table.setStyle(TableStyle(settings))
    return table


def photo(canvas, value, slug, inline_caption, y, draw):
    caption, filename = value
    path = HERE / filename
    with Image.open(path) as im:
        w, h = im.size
    figure = f"FIG. {photo_ids[slug]:02d}"
    width = BODY if inline_caption else 357
    height = width*h/w
    if draw:
        canvas.drawImage(ImageReader(str(path)), M, y-height, width, height)
    if inline_caption:
        p = paragraph(caption, style(10.3, 14.3, color=MUTED))
        _, ph = p.wrap(width-56, H)
        if draw:
            text(canvas, figure, M, y-height-18, "Mono", 9.3, LINK)
            p.drawOn(canvas, M+56, y-height-ph-7)
        return height+ph+8
    x = M+width+18
    p = paragraph(caption, style(10.65, 15.5, color=MUTED))
    _, ph = p.wrap(RIGHT-x, H)
    if ph+40 > height:
        raise ValueError("Shorten caption on "+slug)
    if draw:
        rule(canvas, x, y-.5, RIGHT-x, LINK, 1.1)
        text(canvas, figure, x, y-21, "Mono", 9.7, LINK)
        p.drawOn(canvas, x, y-ph-31)
    return height


def block(canvas, kind, value, y, slug, spec, accent, inline_caption, draw):
    if kind == "photo":
        return photo(canvas, value, slug, inline_caption, y, draw)
    if kind == "diagram" and value == "booticon":
        if draw:
            canvas.drawImage(ImageReader(str(ROOT/"resources/icons/app-icon.png")), M, y-66, 66, 66)
            text(canvas, "DriftOS in the boot menu", M+82, y-22, "InterBold", 13)
            text(canvas, "Look for the red D when you insert the USB stick.", M+82, y-43, "Inter", 11.6, MUTED)
        return 66
    if kind == "diagram" and value == "bundle":
        kind, value = "table", plugin_rows()
    if kind == "diagram":
        if draw:
            draw_figure(canvas, value, M, y-116, BODY, 116)
        return 116
    if kind == "table":
        table = make_table(value, slug, spec)
        _, height = table.wrap(BODY, H)
        if draw:
            table.drawOn(canvas, M, y-height)
        return height
    left = right = pad = 0
    st = style(spec.body, spec.leading)
    if kind == "step":
        number, value = value
        left = 32
        if draw:
            text(canvas, number.zfill(2), M, y-spec.body, "Mono", spec.body-.35, accent)
    elif kind == "aside":
        pad = 11
        left, right = 16, 14
        st = style(spec.body-.55, spec.leading-.55)
    elif kind == "heading":
        st = style(15.5, 20, font="InterBold", color=INK)
    elif kind == "lead":
        st = style(spec.lead, spec.lead*1.39, color=MUTED)
    p = paragraph(value, st)
    _, height = p.wrap(BODY-left-right, H)
    if draw:
        if pad:
            canvas.setFillColor(WASH)
            canvas.rect(M, y-height-2*pad, BODY, height+2*pad, fill=1, stroke=0)
            canvas.setFillColor(accent)
            canvas.rect(M, y-height-2*pad, 2.6, height+2*pad, fill=1, stroke=0)
        p.drawOn(canvas, M+left, y-height-pad)
    return height+2*pad


def layout(canvas, slug, blocks, spec, accent, inline_caption, draw=False):
    top = y = 653
    prev = None
    for kind, value in blocks:
        if prev == "heading":
            y -= spec.gap*.46
        elif prev == "lead":
            y -= spec.gap*1.32
        elif kind in ("heading", "aside") or prev == "photo":
            y -= spec.gap*1.27
        elif prev == kind == "step":
            y -= spec.gap*.84
        elif prev:
            y -= spec.gap
        y -= block(canvas, kind, value, y, slug, spec, accent, inline_caption, draw)
        prev = kind
    return top-y


def render(canvas):
    cover(canvas, REVISION)
    toc(canvas)
    last_chapter = None
    for chapter, title, slug, content in pages:
        number = chapter_numbers[chapter]
        accent = ACCENTS[number-1]
        sheet(canvas, page_numbers[slug], chapter)
        if chapter != last_chapter:
            canvas.bookmarkPage("chapter-" + str(number))
            canvas.addOutlineEntry(f"{number:02d}  {chapter}", "chapter-" + str(number), closed=True)
        canvas.bookmarkPage(slug)
        canvas.addOutlineEntry(title, slug, level=1)
        size = min(33, BODY/pdfmetrics.stringWidth(title, "InterBold", 1))
        if size < 27:
            raise ValueError("Shorten title "+title)
        text(canvas, title, M-1.6, 681, "InterBold", size)
        blocks = list(sequence(content))
        if slug in ("indexam", "indexnz"):
            index(canvas, slug, blocks[0][1])
        else:
            if blocks[0][0] == "text" and slug != "platform":
                blocks[0] = ("lead", blocks[0][1])
            choices = [(i, True) for i in range(len(SPECS))]
            if slug in photo_ids:
                choices = [(0,True),(1,True),(2,True),(3,True),(0,False),(1,False),
                           (2,False),(3,False),(4,False),(5,False)]
            for i, wide in choices:
                height = layout(canvas, slug, blocks, SPECS[i], accent, wide)
                if height <= 583:
                    break
            else:
                raise ValueError(f"Reflow {slug}, {height-583:.1f} pt over")
            layout(canvas, slug, blocks, SPECS[i], accent, wide, True)
        last_chapter = chapter
        canvas.showPage()


if __name__ == "__main__":
    output = sys.argv[1] if len(sys.argv) > 1 else str(ROOT/"deliverables/manual/DriftOS User Manual.pdf")
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    pdf = Canvas(output, pagesize=(W,H), pageCompression=1, invariant=True)
    pdf.setTitle("DriftOS User Manual")
    pdf.setCreator("DriftOS manual layout")
    pdf.setAuthor("DriftOS documentation")
    pdf.setSubject("DriftOS 0.0.8-fix1 release " + REVISION)
    render(pdf)
    pdf.save()
    print(f"{len(pages)} topics, {toc_pages} contents pages")
