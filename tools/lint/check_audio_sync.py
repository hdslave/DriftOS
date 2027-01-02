#!/usr/bin/env python3
"""Verify a pair of working trees, or carry shared audio changes to their companion."""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

if __package__:
    from .check_slot_sync import differences, snapshot as slots
else:
    from check_slot_sync import differences, snapshot as slots

APPS = ("DriftOS", "DriftMix")
TREES = (
    "src/base/rt", "src/base/simd", "src/dsp", "src/engine", "src/services/decks",
    "src/gui/screens/lfo", "src/gui/screens/xyfx", "tests/unit/dsp",
)
LOCK = "tools/lint/audio_adapters.json"
FILES = (
    "src/app/DeckHost.cpp", "src/app/DeckHost.h", "src/app/XyPad.cpp", "src/app/XyPad.h",
    "src/app/views/frame/XyFxViews.cpp", "src/app/views/track/Deck.cpp", "src/app/views/track/Lfo.cpp",
    "src/app/UtilitySync.cpp", "src/app/UtilitySync.h",
    "src/base/Limits.h", "src/base/DeckLoop.h", "src/base/FxSlot.h", "src/base/TrackModRoute.h",
    "src/base/XyGravity.h", "src/base/XyTracks.h", "src/domain/StepLfo.h", "src/domain/ModelSlots.h",
    "src/domain/VelocityCurve.cpp", "src/domain/VelocityCurve.h", "src/model/LfoLaw.h", "src/model/AftertouchLaw.h",
    "src/gui/screens/trackmenu/DeckPicture.cpp", "src/gui/screens/trackmenu/DeckPicture.h",
    "src/gui/screens/trackmenu/DeckWave.cpp", "src/gui/screens/trackmenu/DeckWave.h",
    "tests/unit/gui/test_deck_picture.cpp",
    "src/gui/widgets/LfoGraph.cpp", "src/gui/widgets/LfoGraph.h",
    "src/services/library/Hash.cpp", "src/services/library/Hash.h",
    "src/services/library/AnalysisLoad.h", "src/services/library/StreamCursor.h",
    "src/services/library/StreamScheduler.cpp", "src/services/library/StreamScheduler.h",
    "src/services/library/CompressedAudio.cpp", "src/services/library/CompressedAudio.h",
    "tests/unit/base/test_simd.cpp", "tests/unit/app/test_decks.cpp", "tests/unit/app/test_xyfx_taps.cpp", "tests/unit/app/test_xyfx_views.cpp",
    "tests/unit/services/test_decks.cpp", "tests/unit/services/test_song_beats.cpp",
    "tests/unit/services/test_song_store.cpp", "tests/unit/engine/test_deck_source.inc",
    *("tests/unit/engine/test_" + name + ".cpp" for name in (
        "ampenv", "ampenv_kernels", "deck_source", "fx_bank", "lfo", "lfo_stage", "mix_kernels",
        "mod_matrix", "pressure_follow", "send_mod", "voice_interp", "xyfx",
    )),
    "tools/lint/check_audio_sync.py", "tools/lint/test_audio_sync.py", LOCK,
)
# Also catch missing files if a matching deletion reaches both repositories.
REQUIRED = (*FILES, "src/engine/sources/DeckSource.cpp", "src/engine/sources/DeckSource.h",
            "src/engine/fx/XyFx.cpp", "src/engine/fx/XyFilter.h", "src/engine/fx/FxBus.h", "src/engine/fx/FxSlotBank.cpp",
            "src/engine/mod/ModMatrix.cpp", "src/engine/mod/LfoStage.cpp", "src/engine/mod/PressureFollow.cpp",
            "src/services/decks/SongAnalysis.h", "src/engine/Engine.cpp",
            "src/services/decks/DeckStreamer.cpp", "src/dsp/stretch/WsolaStretcher.cpp")


def audio_changes(repo, base):
    diff = subprocess.run(["git", "diff", "--quiet", "--no-renames", "--no-ext-diff",
                           base, "HEAD", "--", *TREES, *FILES], cwd=repo)
    if diff.returncode == 1:
        return True
    diff.check_returncode()
    return False


def inventory(root):
    paths = set(REQUIRED)
    for tree in TREES:
        files = {f.relative_to(root).as_posix() for f in (root / tree).rglob("*")
                 if f.is_file() and not f.name.startswith(".")}
        if not files:
            raise ValueError(f"{root}: missing or empty {tree}")
        paths.update(files)
    result = {}
    for path in paths:
        f = root / path
        if f.resolve() != f or not f.is_file():
            raise ValueError(f"{root}: missing or invalid {path}")
        result[path] = f.read_bytes()
    return result


def digest(value):
    return hashlib.sha256(value).hexdigest() if value is not None else "-"


def boundaries(left, right):
    # A new difference never becomes an exception automatically. Each existing
    # exception names the exact pair, including absence in one application.
    return {p: digest(left.get(p)) + " " + digest(right.get(p))
            for p in sorted(left.keys() | right.keys()) if left.get(p) != right.get(p)}


# Also compare the shared processing inside host files. A reviewed change to
# transport, output selection or preferences must never hide an LFO/AT fork.
SECTIONS = (
    ("src/engine/Engine.cpp", b"void Engine::stepModulation()"),
    ("src/engine/bridge/ParamApply.cpp", b"bool lfo(Engine&"),
    ("src/app/UtilitySync.cpp", b"    if (all || c.atAttackMs"),
)


def routing(left, right):
    for path, start in SECTIONS:
        sections = []
        for files in (left, right):
            text = files[path].replace(b"\r\n", b"\n")
            if text.count(start) != 1:
                raise ValueError(f"Expected one {start!r} in {path}")
            first = text.index(start)
            sections.append(text[first:text.index(b"\n}", first)])
        if sections[0] != sections[1]:
            yield f"Shared modulation differs in {path}"


def verify(left, right, approved):
    actual = boundaries(left, right)
    errors = []
    for p in sorted(actual.keys() | approved.keys()):
        if actual.get(p) == approved.get(p):
            continue
        if p not in actual:
            what = "retired adapter"
        elif p in approved:
            what = "changed adapter"
        else:
            what = "different" if p in left and p in right else "missing in " + APPS[int(p in left)]
        errors.append(f"{what}: {p}")
    return errors


def review(roots, maps, approved, names):
    actual = boundaries(*maps)
    for name in names:
        if name not in approved:
            raise ValueError(f"{name} is shared. Port the change in both apps.")
        if name in actual:
            approved[name] = actual[name]
        else:
            del approved[name]
    data = json.dumps(approved, indent=2, sort_keys=True) + "\n"
    for root in roots:
        (root / LOCK).write_text(data)


def run_git(root, *args):
    return subprocess.check_output(["git", *args], cwd=root)


def transfer(source, target, base, candidates, write):
    # The receiver must still contain the exact pre-change bytes, even if its
    # branch is clean. Validate the complete set before touching any file.
    revision = run_git(source, "rev-parse", "--verify", "--end-of-options", base + "^{commit}").strip().decode()
    prior = set(run_git(source, "ls-tree", "-r", "-z", "--name-only", revision).decode().split("\0"))
    plan = []
    for p in sorted(candidates):
        if not p.startswith(("src/", "tests/")):
            continue
        src, dst = source / p, target / p
        if src.resolve() != src or dst.resolve() != dst or not src.is_file():
            raise ValueError(f"Missing or invalid path, reconcile manually: {p}")
        if dst.exists() and src.read_bytes() == dst.read_bytes():
            continue
        before = run_git(source, "show", revision + ":" + p) if p in prior else None
        if src.read_bytes() == before:
            raise ValueError(f"Only the companion changed: {p}")
        if (dst.read_bytes() if dst.exists() else None) != before:
            raise ValueError(f"Companion differs from the base, reconcile manually: {p}")
        plan.append((src, dst))
    for src, dst in plan:
        print(("Copy " if write else "Would copy ") + str(dst.relative_to(target)))
        if write:
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(src.read_bytes())
    return len(plan)


def paired(roots):
    left, right = (inventory(r) for r in roots)
    if left[LOCK] != right[LOCK]:
        raise ValueError(f"Different {LOCK}. Reconcile the two reviews first.")
    approved = json.loads(left[LOCK])
    return (left, right), approved


def revision(app, files, processors):
    """Derive the same ID from either checkout, even on an offline build host."""
    approved = json.loads(files[LOCK])
    index = APPS.index(app)
    entries = {}
    for path, hashes in approved.items():
        pair = hashes.split()
        if len(pair) != 2 or digest(files.get(path)) != pair[index]:
            raise ValueError(f"{app}: unreviewed adapter change in {path}")
        entries[path] = hashes
    for path, data in {**files, **processors}.items():
        if path not in approved and path != LOCK:
            # The slot checker canonicalizes the two Ducker selector layouts.
            if not isinstance(data, bytes):
                data = json.dumps(data, sort_keys=True).encode()
            entries[path] = digest(data)
    return digest(json.dumps(entries, sort_keys=True).encode())[:16]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, nargs="+", help="DriftOS then DriftMix, or one checkout with --id")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--id", choices=APPS, help="print just the audio ID from one checkout")
    mode.add_argument("--from", dest="source", choices=APPS, help="preview shared changes from this checkout")
    mode.add_argument("--review-adapter", action="append", metavar="PATH",
                      help="record both versions of one existing specialization after reviewing its diff")
    parser.add_argument("--base", help="source revision before the change, required with --from")
    parser.add_argument("--write", action="store_true", help="apply the previewed transfer")
    args = parser.parse_args()
    if bool(args.source) != bool(args.base) or (args.write and not args.source):
        parser.error("use --from APP --base REF [--write]")
    roots = tuple(root.resolve() for root in args.checkout)
    if args.id:
        if len(roots) != 1:
            parser.error("--id requires exactly one checkout")
        print(revision(args.id, inventory(roots[0]), slots(roots[0], args.id)))
        return
    if len(roots) != 2:
        parser.error("supply the DriftOS and DriftMix checkout paths")

    if roots[0] == roots[1]:
        parser.error("use two different checkouts")
    maps, approved = paired(roots)
    if args.review_adapter:
        review(roots, maps, approved, args.review_adapter)
        maps, approved = paired(roots)
    if args.source:
        i = APPS.index(args.source)
        # Ducker and Limits.h have app-specific values checked by the slot checker.
        shared = set(maps[0]).union(maps[1]).difference(approved)
        for root, app in zip(roots, APPS):
            shared.update(p for p, v in slots(root, app).items() if isinstance(v, bytes))
        shared.difference_update(approved)
        count = transfer(roots[i], roots[1 - i], args.base, shared, args.write)
        if not args.write:
            print(f"Preview only. {count} shared file(s) to copy.")
            return
        maps, approved = paired(roots)
    processors = [slots(root, app) for root, app in zip(roots, APPS)]
    errors = [*verify(*maps, approved), *routing(*maps), *differences(*processors)]
    if errors:
        sys.exit("\n".join(errors) + "\nReconcile both checkouts. See CONTRIBUTING.md.")
    ids = [revision(*parts) for parts in zip(APPS, maps, processors)]
    if ids[0] != ids[1]:
        sys.exit(f"Inconsistent audio IDs: {ids}")
    paths = set().union(*maps, *processors)
    print(f"Audio pair {ids[0]} across {len(paths)} paths, {len(approved)} reviewed adapters.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
