#!/usr/bin/env python3
"""Build the offline preset catalog from MIDI Guide and bundled controller maps."""

import argparse
import csv
import unicodedata
from pathlib import Path


def number(text, limit=127):
    try:
        value = int(text or "")
    except ValueError:
        return None
    return value if 0 <= value <= limit else None


def controls(row):
    msb = number(row.get("cc_msb"))
    lsb = row.get("cc_lsb", "")
    if msb is not None and not lsb:
        yield 0, msb, number(row.get("cc_default_value"))
    if msb is not None and msb < 32 and number(lsb) == msb + 32:
        yield 1, msb, number(row.get("cc_default_value"), 16383)
    hi, lo = number(row.get("nrpn_msb")), number(row.get("nrpn_lsb"))
    if hi is not None and lo is not None:
        yield 2, hi * 128 + lo, number(row.get("nrpn_default_value"), 16383)


def search_name(text):
    text = unicodedata.normalize("NFKD", text.casefold()).replace("ø", "o")
    return "".join(c for c in text if c.isascii() and c.isalnum())


def search_index(names):
    yield "@SEARCH"
    yield from names
    yield "@SUFFIXES"
    suffixes = sorted((name[offset:], item, offset)
                      for item, name in enumerate(names) for offset in range(len(name)))
    for _, item, offset in suffixes:
        yield f"{item}\t{offset}"


def guide_lines(path):
    seen = set()
    with path.open(encoding="utf-8-sig", newline="") as source:
        for row in csv.DictReader(source):
            name = " ".join((row.get("parameter_name") or "").split())
            if not name:
                continue
            section = " ".join((row.get("section") or "").split())
            for mode, address, default in controls(row):
                if (mode, address) not in seen:
                    seen.add((mode, address))
                    yield f"{mode}\t{address}\t{default if default is not None else 0}\t{section}\t{name}"


def virus_profiles():
    # Each model has its own searchable name and stable project key.
    # The shared maps have the performance controls first for the four CC pages.
    families = {
        "pre_ti": ("B", "KB", "Classic", "Indigo", "Rack Classic",
                   "C", "KC", "Indigo 2", "Indigo 2 Redback", "Rack XL"),
        "ti": ("TI", "TI Keyboard", "TI Polar", "TI Snow",
               "TI2", "TI2 Keyboard", "TI2 Polar", "TI2 Darkstar"),
    }
    keyboards = {"KB", "Indigo", "KC", "Indigo 2", "Indigo 2 Redback",
                 "TI Keyboard", "TI Polar", "TI2 Keyboard", "TI2 Polar", "TI2 Darkstar"}
    path = Path(__file__).with_name("access-virus-cc.tsv")
    with path.open(encoding="utf-8", newline="") as source:
        rows = list(csv.DictReader(source, delimiter="\t"))
    seen = set()
    maps = {family: [] for family in families}
    for row in rows:
        cc = number(row["cc"])
        # A dash omits the control and an equals sign shares the older label.
        legacy_name = row["pre_ti"]
        ti_name = legacy_name if row["ti"] == "=" else row["ti"]
        if cc is None or cc in seen or not row["section"] or (legacy_name == ti_name == "-"):
            raise ValueError(f"Invalid or duplicate Access Virus CC: {row}")
        seen.add(cc)
        for family, name in (("pre_ti", legacy_name), ("ti", ti_name)):
            if name and name != "-":
                maps[family].append((cc, f"0\t{cc}\t0\t{row['section']}\t{name}"))

    for family, models in families.items():
        for model in models:
            yield ("Access", f"Virus {model}"), [
                line for cc, line in maps[family] if cc != 122 or model in keyboards
            ]


def catalog(root):
    yield "MIDI Guide presets 1"
    names = [search_name("Pioneer DJ TORAIZ AS-1"), search_name("Generic MIDI")]
    devices = {(path.parent.name, path.stem): list(guide_lines(path))
               for path in root.glob("*/*.csv")
               if (path.parent.name, path.stem) != ("Pioneer DJ", "Toraiz AS-1")}
    devices.update(virus_profiles())
    # The desktop suffix belongs to the search name, so saved profile keys stay stable.
    desktop_names = {"Virus TI", "Virus TI2"}
    for maker, model in sorted(devices, key=lambda key: (key[0].casefold(), key[1].casefold(), key)):
        lines = devices[maker, model]
        if lines:
            yield f"@{maker}/{model}"
            yield from lines
            alias = " Desktop" if maker == "Access" and model in desktop_names else ""
            names.append(search_name(maker + model + alias))
    yield from search_index(names)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_bytes(("\n".join(catalog(args.checkout)) + "\n").encode("utf-8"))
