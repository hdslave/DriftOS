#!/usr/bin/env python3
"""Compare the shared effect slots in two source trees, including uncommitted edits."""
import argparse
import re
import subprocess
import sys
from pathlib import Path

TREES = ("src/fx", "src/dsp/kernels", "tests/unit/fx")
REQUIRED = {
    "src/fx/EffectRegistry.cpp", "src/fx/FxProcessor.cpp", "src/fx/effects/Ducker.cpp",
    "src/fx/effects/Ducker.h", "src/fx/knobs/ducker.cpp", "src/dsp/kernels/strip_kernels.h",
    "src/base/Limits.h", "tests/bench/bench_fx.cpp", "tests/bench/fx_static_fingerprint.cpp",
    "tools/lint/check_slot_sync.py", "tools/lint/test_slot_sync.py", ".github/workflows/slot-sync.yml",
}
INCLUDE = re.compile(rb'^\s*#\s*include\s*["<]((?:base|dsp)/[\w./-]+)[">]', re.MULTILINE)
DIMENSIONS = ("kEngineRate", "kBlockFrames", "kTracks", "kKnobs", "kEffectPage",
              "kEffectKnobs", "kEffectTelemetry", "kInsertsPerTrack")


def slot_changes(repo, base):
    """Only a successful, empty diff can skip the peer checkout."""
    # Include newly referenced helpers. Disable rename detection to catch moves out of scope.
    paths = sorted(REQUIRED.union(TREES, {"src/base", "src/dsp"}))
    diff = subprocess.run(["git", "diff", "--quiet", "--no-renames", "--no-ext-diff",
                           base, "HEAD", "--", *paths], cwd=repo, stderr=subprocess.PIPE, text=True)
    if diff.returncode == 1:
        return True
    diff.check_returncode()
    return False


def dimensions(source, app):
    # Limits.h also contains app-specific pad, deck and song settings.
    values = {}
    for key in DIMENSIONS + (("kDecks",) if app == "DriftMix" else ()):
        matches = re.findall(r"\b" + key + r"\s*=\s*([^;]+);", source)
        if len(matches) != 1:
            raise ValueError(f"{app} src/base/Limits.h: expected one definition of {key}")
        values[key] = matches[0].strip()
    if values["kTracks"] != "16" or values.pop("kDecks", "4") != "4":
        raise ValueError(f"{app} src/base/Limits.h: review Ducker source counts")
    return values


def ducker(path, source, app):
    # Only the source selector differs. Keep the entire DSP and all other controls in the check.
    mix = app == "DriftMix"
    if path == "src/fx/effects/Ducker.cpp":
        count = "kDecks" if mix else "kTracks"
        clamp = f"value > base::{count} - 1 ? base::{count} - 1 : value"
        if source.count(clamp) != 1:
            raise ValueError(f"{app} {path}: expected source clamp using {count}")
        return source.replace(clamp, "<source clamp>")
    if path == "src/fx/effects/Ducker.h":
        return source.replace("deck 0…3" if mix else "track 0…15", "<source range>")
    label, count = ("DECK", 4) if mix else ("TRACK", 16)
    labels = r",\s*".join(f'"{label} {i}"' for i in range(1, count + 1))
    source, n = re.subn(r"kTrackLabels\[\] = \{" + labels + r"\};", "kTrackLabels[] = {};", source)
    if n != 1:
        raise ValueError(f"{app} {path}: expected {count} ordered {label} labels")
    return source.replace(f"{label} 1 … {label} {count} → 0 … {count - 1}", "<source labels>")


def snapshot(root, app):
    pending = set(REQUIRED)
    for directory in TREES:
        files = {p.relative_to(root).as_posix() for p in (root / directory).rglob("*")
                 if p.is_file() and not p.name.startswith(".")}
        if not files:
            raise ValueError(f"{app}: missing or empty {directory}")
        pending.update(files)

    result = {}
    while pending:
        path = pending.pop()
        if path in result:
            continue
        file = root / path
        if not file.is_file() or not file.resolve().is_relative_to(root):
            raise ValueError(f"{app}: missing or invalid {path}")
        data = file.read_bytes()
        if path == "src/base/Limits.h":
            result[path] = dimensions(data.decode(), app)
        elif path in ("src/fx/effects/Ducker.cpp", "src/fx/effects/Ducker.h", "src/fx/knobs/ducker.cpp"):
            result[path] = ducker(path, data.decode(), app)
        else:
            result[path] = data

        # Follow slot dependencies, including transitive SIMD helpers and out-of-line implementations.
        if path.startswith("src/"):
            for include in INCLUDE.findall(data):
                header = Path("src") / include.decode()
                pending.add(header.as_posix())
                impl = header.with_suffix(".cpp")
                if (root / impl).is_file():
                    pending.add(impl.as_posix())
    return result


def differences(os_files, mix_files):
    for path in sorted(os_files.keys() | mix_files.keys()):
        if path not in os_files:
            yield f"Only in DriftMix: {path}"
        elif path not in mix_files:
            yield f"Only in DriftOS: {path}"
        elif os_files[path] != mix_files[path]:
            yield f"Different: {path}"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driftos", type=Path)
    parser.add_argument("driftmix", type=Path)
    args = parser.parse_args()
    try:
        os_files = snapshot(args.driftos.resolve(), "DriftOS")
        mix_files = snapshot(args.driftmix.resolve(), "DriftMix")
    except (OSError, ValueError) as error:
        sys.exit(str(error))
    errors = list(differences(os_files, mix_files))
    if errors:
        print("\n".join(errors), file=sys.stderr)
        sys.exit("Update both apps. For paired PRs, push the same branch name in both repositories and rerun.")
    print(f"DriftOS and DriftMix effect slots match across {len(os_files)} files.")


if __name__ == "__main__":
    main()
