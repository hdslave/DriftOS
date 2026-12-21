#!/usr/bin/env python3
"""Check the printed manual against the editable book and its images."""
from collections import Counter
import hashlib
from pathlib import Path
import re
import sys

from PIL import Image
from pypdf import PdfReader
from layout import HERE, ROOT, REVISION, pages, page_numbers, toc_pages, sequence


def check(document):
    reader = PdfReader(document)
    number = {p.indirect_reference.idnum: i for i, p in enumerate(reader.pages, 1)}
    assert len(number) == len(pages)+toc_pages+1
    assert REVISION in reader.metadata.subject
    assert REVISION[:8] in reader.pages[0].extract_text()
    checksums = dict(line.split()[::-1] for line in (HERE/"images.sha256").read_text().splitlines())
    photos = set()
    links, external = 0, 0
    destinations = {}
    terms, indexed = [], set()
    for n, pdf_page in enumerate(reader.pages, 1):
        text = pdf_page.extract_text()
        assert text.strip() and not any(bad in text for bad in ("[[", "]]", "\ufffd", "\x00")), n
        dest = []
        for ref in pdf_page.get("/Annots", []):
            item = ref.get_object()
            x0, y0, x1, y1 = item["/Rect"]
            assert 0 <= x0 < x1 <= 612 and 0 <= y0 < y1 <= 792, (n, item)
            if "/Dest" in item:
                dest.append(number[item["/Dest"][0].idnum])
                links += 1
            else:
                assert item["/A"]["/URI"].startswith("https://"), n
                external += 1
        destinations[n] = dest
        if n < toc_pages+2:
            continue
        _, title, slug, content = pages[n-toc_pages-2]
        assert page_numbers[slug] == n
        assert title in text and f"\n{n}\n" in text, (n, title)
        assert dest[0] == 1 and 2 <= dest[1] <= 1+toc_pages
        assert dest[2:5] == [page_numbers[k] for k in ("keys","glossary","indexam")]
        expected = []
        for kind, value in sequence(content):
            if kind == "photo":
                path = value[1]
                assert hashlib.sha256((HERE/path).read_bytes()).hexdigest() == checksums[path]
                expected.append(HERE/path)
                photos.add(path)
            elif kind == "diagram" and value == "booticon":
                expected.append(ROOT/"resources/icons/app-icon.png")
            elif kind == "table" and slug in ("indexam", "indexnz"):
                wanted = []
                for term, marks in value:
                    targets = re.findall(r"\[\[(\w+)\]\]", marks)
                    terms.append(term.lower())
                    indexed.update(targets)
                    wanted.extend(page_numbers[k] for k in [targets[0], *targets])
                assert Counter(dest[6:]) == Counter(wanted), slug
        assert len(expected) == len(pdf_page.images), n
        for path, image in zip(expected, pdf_page.images):
            with Image.open(path) as source:
                assert image.image.size == source.size
                assert image.image.convert("RGB").tobytes() == source.convert("RGB").tobytes(), path
    assert sorted(set(terms)) == terms
    assert indexed == set(page_numbers) - {"indexam", "indexnz"}
    assert photos == set(checksums)
    toc_targets = {d for n in range(2, toc_pages+2) for d in destinations[n]}
    assert set(page_numbers.values()) <= toc_targets
    print(f"Verified {len(number)} pages, {len(terms)} index entries, {links} internal links, "
          f"{external} web links, {len(photos)} captures and the app icon.")


if __name__ == "__main__":
    check(Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT/"deliverables/manual/DriftOS User Manual.pdf")
