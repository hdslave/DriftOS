#!/usr/bin/env python3
"""Build and run only the tests a change touches.

  tools/quick-tests.py                  the change since the nearest merge base with origin/main or upstream/main,
                                        uncommitted edits included
  tools/quick-tests.py --base REF       the change since REF
  tools/quick-tests.py PATH...          as if PATH... had changed
  tools/quick-tests.py --list           print what would run, build nothing
  options: --preset P (a configure preset of CMakePresets.json that builds and runs the tests on this machine: headless,
           the default, linux-gcc, linux-clang, linux-release), --jobs N, --limit SECONDS (per part of a test file, 300),
           --wide (no cap on how many test files one change selects)

Which tests: a changed test file (tests/unit/<module>/*.cpp, tests/snapshot/*.cpp) selects itself. A changed source or
header under src/, sdk/ or tests/ (a test helper, a fixture) selects the nearest test files that include it (the graph
is read from the files' #include lines): the first level of the include graph that has any (test files that include it
directly or through test helpers; else those that include a src header that includes it, or the header of a src
source that includes it, and so on) and the level after it, so a DSP kernel's change also runs its effect's tests. A
source file stands for its header of the same name. A source built into a test plug-in or tool (tests/CMakeLists.txt,
sdk/sp16-clap/CMakeLists.txt: clap_effect_fixture, the SDK's example synth, clap_probe_tool) also selects the test
files that name that target, directly or through a test helper's one-line accessor they call (effectFixture()). A
source with no header of its own (a view or screen that registers itself) selects the test files that name an id it
registers (`.id = "track.menu"`, `addCommand("fx.select", ...)`) or are named after it (Lfo.cpp: test_track_lfo), else
those named after a word of its name, else those that include a header from its folder or the nearest parent folder
that has one. A header or source that no test file includes selects by the ids and the name of its own source and of
the header-less sources that include it (PluginFx.h: the FX views' tests); the program's main() is no test's
(Main.cpp, and Bootstrap.cpp that only it includes: "no test reaches it"). When one change reaches more than 24 test
files (a core header), only those named after it or including it directly run, else those of its own module
(ParamRegistry.h: test_param_registry, ...; src/model/fields.def: tests/unit/model); --wide runs them all. A changed
Python test (tests/unit/<area>/test_*.py) selects itself. Any other file (a tool, a script, a resource, test data)
selects the Python tests and the test files that name it, and the ctest tests of tests/CMakeLists.txt whose command
names it (tools/gen/gen_app_info.py: "app: app-info note"). Docs and CMake files select nothing; golden and bench tests
are never selected here.

Each test file belongs to the executable tests/CMakeLists.txt builds from its folder (tests_<module>, tests_snapshot);
a module the preset does not build (platform_linux on headless, platform_headless on the desktop) is reported and left
out.

How they run: each selected C++ test executable is built (only those targets), then each selected test file runs in
processes of its own in build/<preset>/tests (as ctest runs them), filtered by Catch2's file tag
(`--filenames-as-tags`), so only its test cases run and none sees state another file left behind; [long], [soak],
[fuzz] and hidden tests are left out. A file with many test cases runs in several parts (Catch2's shards). --jobs of
these processes run side by side, the longest files first. The cases tagged [serial] (tests/CMakeLists.txt) come after
them, one file at a time. A module's ENV from tests/CMakeLists.txt is added to the environment. Python and ctest tests
run through ctest. The run stops a part after --limit seconds. Exit status 1 on a build failure, a test failure or a
timeout; 2 on bad arguments (an unknown preset or one that builds no tests here, a --base git does not know).

This is the quick check for day-to-day work. The full suite stays `ctest --preset <preset>` (every test).
"""
from __future__ import annotations

import argparse
import collections
import concurrent.futures
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import typing

ROOT = pathlib.Path(__file__).resolve().parent.parent
HEADER_EXT = {".h", ".hpp", ".inc", ".def"}
SOURCE_EXT = {".cpp", ".cc", ".c", ".mm"}
SCAN = ("src", "tests", "sdk")
INCLUDE_ROOTS = ("src", "tests", "sdk/sp16-clap/include", "sdk/sp16-clap/example", "")
INCLUDE = re.compile(r'^\s*#\s*include\s+["<]([^">]+)[">]', re.M)
DEFINES_MAIN = re.compile(r"^\s*int\s+main\s*\(", re.M)
REGISTERED_ID = re.compile(r'(?:\.id\s*=\s*|\badd(?:View|Command)\(\s*)"([^"]+)"')
TEST_CASE = re.compile(r"\b(TEST_CASE|TEST_CASE_METHOD|TEMPLATE_TEST_CASE|TEMPLATE_LIST_TEST_CASE|SCENARIO|"
                       r"METHOD_AS_TEST_CASE)\b")
EXCLUDED_TAGS = "~[long]~[soak]~[fuzz]~[.]"
SERIAL_TAG = "[serial]"  # a case that needs the machine to itself (tests/CMakeLists.txt)
CASES_A_PART = 8  # test cases of one file in one process: a long file does not hold up the others then
ACCESSOR = re.compile(r"\s*(?:static\s+)?inline\s+[\w:<>,*&\s]+?\b(\w+)\s*\([^)]*\)\s*(?:const\s*)?\{.*\}\s*$")
CAP = 24  # more test files than this for one change: keep those named after it, including it or of its module
GENERIC = {"test", "tests", "screen", "engine", "model", "util", "core", "app", "impl", "common", "base", "types",
           "catalogue", "main", "kernel", "kernels"}
NO_TESTS = {".md"}  # documentation: no test reads it
TARGET_CALL = re.compile(r"\b(?:app_clap_fixture|sp16_clap_plugin|add_executable|add_library)\(\s*([A-Za-z0-9_]+)"
                         r"([^)]*)\)")
CTEST_CALL = re.compile(r'\badd_test\(\s*NAME\s+"([^"$]+)"([^)]*)\)')


# ---- the preset --------------------------------------------------------------------------------------------------

def usage_error(message: str) -> None:
    print(f"quick-tests: {message}", file=sys.stderr)
    raise SystemExit(2)


def configure_presets() -> dict[str, dict]:
    presets: dict[str, dict] = {}
    for file in ("CMakePresets.json", "CMakeUserPresets.json"):
        if (ROOT / file).is_file():
            for p in json.loads((ROOT / file).read_text(encoding="utf-8")).get("configurePresets", []):
                presets[p["name"]] = p
    return presets


def resolve(name: str, presets: dict[str, dict]) -> dict:
    """A configure preset with its inherited cache variables and toolchain file (the child wins, then the first
    listed parent)."""
    p = presets[name]
    out: dict = {"cache": {}, "toolchain": None}
    parents = p.get("inherits", [])
    for parent in [parents] if isinstance(parents, str) else reversed(parents):
        base = resolve(parent, presets)
        out["cache"].update(base["cache"])
        out["toolchain"] = base["toolchain"] or out["toolchain"]
    for key, value in p.get("cacheVariables", {}).items():
        out["cache"][key] = value["value"] if isinstance(value, dict) else value
    out["toolchain"] = p.get("toolchainFile", out["toolchain"])
    return out


def runnable(name: str, presets: dict[str, dict]) -> str | None:
    """Why `name` cannot run the tests on this machine, or None."""
    r = resolve(name, presets)
    if str(r["cache"].get("APP_BUILD_TESTS", "ON")).upper() in ("OFF", "0", "FALSE", "NO"):
        return "builds no tests (APP_BUILD_TESTS=OFF)"
    if r["toolchain"]:
        return "cross-compiles: its tests run under qemu-arm (scripts/armel-check.sh)"
    return None


def check_preset(name: str) -> str:
    """The preset's APP_PLATFORM; exits 2 for a preset the selector cannot use."""
    presets = configure_presets()
    usable = sorted(n for n, p in presets.items() if not p.get("hidden") and runnable(n, presets) is None)
    if name not in presets or presets[name].get("hidden"):
        usage_error(f'no configure preset "{name}" in CMakePresets.json; the selector takes one that builds and runs '
                    f"the tests here: {', '.join(usable)}")
    why = runnable(name, presets)
    if why:
        usage_error(f"preset {name} {why}; the selector takes {', '.join(usable)}")
    return str(resolve(name, presets)["cache"].get("APP_PLATFORM", "linux"))


# ---- what tests/CMakeLists.txt builds -----------------------------------------------------------------------------

def strip_comments(text: str) -> str:
    return re.sub(r"#[^\n]*", "", text)


def unit_modules(platform: str) -> tuple[set[str], dict[str, dict[str, str]]]:
    """The tests/unit/<module> folders built as tests_<module> for `platform` (app_unit_tests() calls; inside an
    `if(APP_PLATFORM STREQUAL "<p>")` block only for that platform), and each module's ENV."""
    built: set[str] = set()
    env: dict[str, dict[str, str]] = {}
    stack: list[str | None] = []  # the platform each open if() block asks for, or None
    for line in strip_comments((ROOT / "tests" / "CMakeLists.txt").read_text(encoding="utf-8")).splitlines():
        m = re.match(r"\s*if\s*\((.*)\)\s*$", line)
        if m:
            want = re.fullmatch(r'\s*APP_PLATFORM\s+STREQUAL\s+"?([a-z0-9_]+)"?\s*', m.group(1))
            stack.append(want.group(1) if want else None)
            continue
        if re.match(r"\s*endif\s*\(", line):
            if stack:
                stack.pop()
            continue
        m = re.match(r"\s*app_unit_tests\(\s*([A-Za-z0-9_]+)(.*)", line)
        if m and all(want in (None, platform) for want in stack):
            built.add(m.group(1))
            e = re.search(r'\bENV\s+"([^"]*)"', m.group(2))
            if e:
                env[m.group(1)] = dict(kv.split("=", 1) for kv in e.group(1).split(";") if "=" in kv)
    return built, env


def fixture_targets() -> dict[str, set[str]]:
    """Source file -> the test plug-ins and tools built from it (not the test executables)."""
    out: dict[str, set[str]] = {}
    for cmake in ("tests/CMakeLists.txt", "sdk/sp16-clap/CMakeLists.txt"):
        path = ROOT / cmake
        if not path.is_file():
            continue
        here = pathlib.PurePosixPath(cmake).parent
        for target, args in TARGET_CALL.findall(strip_comments(path.read_text(encoding="utf-8"))):
            if target.startswith(("tests_", "app_golden", "bench_")):
                continue
            for token in args.split():
                token = token.replace("${CMAKE_CURRENT_SOURCE_DIR}/", "").replace("${PROJECT_SOURCE_DIR}/", "/")
                if "$" in token or pathlib.PurePosixPath(token).suffix not in SOURCE_EXT:
                    continue
                source = token[1:] if token.startswith("/") else (here / token).as_posix()
                out.setdefault(source, set()).add(target)
    return out


def ctest_commands() -> dict[str, tuple[str, set[str]]]:
    """The ctest tests tests/CMakeLists.txt adds by hand (add_test with a literal name): name -> (its command, the
    targets whose files it runs)."""
    text = strip_comments((ROOT / "tests" / "CMakeLists.txt").read_text(encoding="utf-8"))
    return {name: (cmd, set(re.findall(r"\$<TARGET_FILE:([A-Za-z0-9_-]+)>", cmd)))
            for name, cmd in CTEST_CALL.findall(text)}


# ---- the change ---------------------------------------------------------------------------------------------------

def git(*args: str) -> str:
    run = subprocess.run(["git", "--no-optional-locks", *args], cwd=ROOT, capture_output=True, text=True)
    if run.returncode != 0:
        sys.exit(f"quick-tests: git {' '.join(args)}: {run.stderr.strip()}")
    return run.stdout


def default_base() -> str:
    """The nearest merge base with origin/main or upstream/main (the fewest commits to HEAD), else HEAD~1."""
    bases = []
    for ref in ("origin/main", "upstream/main"):
        if subprocess.run(["git", "rev-parse", "-q", "--verify", ref], cwd=ROOT, capture_output=True).returncode == 0:
            run = subprocess.run(["git", "merge-base", "HEAD", ref], cwd=ROOT, capture_output=True, text=True)
            if run.returncode == 0:
                base = run.stdout.strip()
                bases.append((int(git("rev-list", "--count", f"{base}..HEAD")), base))
    return min(bases)[1] if bases else "HEAD~1"


def changed_files(base: str | None) -> tuple[str, list[str]]:
    if base is None:
        base = default_base()
    elif subprocess.run(["git", "rev-parse", "-q", "--verify", f"{base}^{{commit}}"], cwd=ROOT,
                        capture_output=True).returncode != 0:
        usage_error(f'--base {base}: git knows no such commit')
    # Committed since base, staged and unstaged, and new files.
    # A submodule counts when its pin moved. Its checkout is not read: in a worktree's container it can lead nowhere.
    names = set(git("diff", "--name-only", "--ignore-submodules=dirty", base).splitlines())
    names |= set(git("ls-files", "--others", "--exclude-standard").splitlines())
    return base, sorted(n for n in names if (ROOT / n).exists() or n.startswith(("src/", "tests/")))


# ---- selecting ----------------------------------------------------------------------------------------------------

def name_tokens(path: str) -> list[str]:
    """The words of a file's name, in order: "ParamRegistry.h" -> ["param", "registry"], "PluginFx.cpp" ->
    ["plugin", "fx"]."""
    stem = pathlib.PurePosixPath(path).stem
    words = re.findall(r"[A-Z]+(?=[A-Z][a-z])|[A-Z]?[a-z]+|[A-Z]+|[0-9]+", stem)
    out = []
    for w in (w.lower() for w in words):
        w = w[:-3] + "y" if w.endswith("ies") else (w[:-1] if w.endswith("s") and len(w) > 4 else w)
        if len(w) >= 2 and w not in GENERIC and w not in out:
            out.append(w)
    return out


def named_after(path: str, tests: set[str], whole_only: bool = False) -> set[str]:
    """The tests named after `path`: those whose file name holds its whole name ("SystemArea.cpp": test_system_area),
    else (unless `whole_only`) those whose file name holds one of its words."""
    words = name_tokens(path)
    if not words:
        return set()
    stems = {t: pathlib.PurePosixPath(t).stem.lower() for t in tests}
    whole = {t for t, s in stems.items() if "_".join(words) in s} if len("_".join(words)) >= 3 else set()
    words = [w for w in words if len(w) >= 3]  # one word alone: long enough to mean something
    return whole if whole or whole_only else {t for t, s in stems.items() if any(w in s for w in words)}


def scan() -> tuple[dict[str, set[str]], dict[str, str]]:
    """The reverse include graph (file -> files including it) and every scanned file's text."""
    files: dict[str, str] = {}
    for top in SCAN:
        for p in (ROOT / top).rglob("*"):
            if p.suffix in HEADER_EXT | SOURCE_EXT and p.is_file():
                files[p.relative_to(ROOT).as_posix()] = p.read_text(errors="replace")
    included_by: dict[str, set[str]] = {}
    for name, text in files.items():
        here = pathlib.PurePosixPath(name).parent.as_posix()
        for inc in INCLUDE.findall(text):
            for top in (here, *INCLUDE_ROOTS):
                cand = pathlib.PurePosixPath(top, inc).as_posix() if top else inc
                if cand in files:
                    included_by.setdefault(cand, set()).add(name)
                    break
    return included_by, files


def test_target(name: str) -> str | None:
    """The executable tests/CMakeLists.txt builds a C++ test source into, or None."""
    parts = name.split("/")
    if pathlib.PurePosixPath(name).suffix not in SOURCE_EXT or parts[0] != "tests":
        return None
    if len(parts) == 3 and parts[1] == "snapshot":
        return "tests_snapshot"
    if len(parts) == 4 and parts[1] == "unit":
        return f"tests_{parts[2]}"
    return None


def python_test_name(name: str) -> str | None:
    """The ctest name of a Python test (tests/CMakeLists.txt: "<area>: <stem>")."""
    p = pathlib.PurePosixPath(name)
    if not (name.startswith("tests/unit/") and p.name.startswith("test_") and p.suffix == ".py"):
        return None
    area = p.relative_to("tests/unit").parent.as_posix()
    return f"{'' if area == '.' else area}: {p.stem}"


def tests_including(starts: set[str], included_by: dict[str, set[str]], is_test, files: dict[str, str],
                    ends: set[str] | None = None, max_depth: int = 8) -> set[str]:
    """The nearest test files that include any of `starts`: the first level of the include graph that has any (a
    test file that includes one, directly or through test helpers under tests/; else one that includes a src header
    that includes one, or the header of a src source that includes one, and so on), plus the level after it, so a
    kernel's change also reaches its effect's tests. The src sources on the way that have no header of their own
    (a view that registers itself) are added to `ends`; the program's main() is no test's."""
    seen, level, found, extra = set(starts), set(starts), set(), None
    for _ in range(max_depth):
        up: set[str] = set()
        todo = list(level)
        while todo:
            for user in included_by.get(todo.pop(), ()):
                if user in seen:
                    continue
                seen.add(user)
                if is_test(user):
                    found.add(user)
                elif pathlib.PurePosixPath(user).suffix in HEADER_EXT:
                    if user.startswith("tests/"):
                        todo.append(user)  # a test helper: same level
                    else:
                        up.add(user)
                elif not user.startswith("tests/"):  # a source stands for its header of the same name
                    own = {h for h in (str(pathlib.PurePosixPath(user).with_suffix(e)) for e in HEADER_EXT)
                           if h in files}
                    up |= own - seen
                    if not own and ends is not None and not DEFINES_MAIN.search(files.get(user, "")):
                        ends.add(user)
        if found:
            extra = 0 if extra is None else extra + 1
            if extra >= 1:
                break
        if not up:
            break
        level = up
    return found


def select(changed: list[str], modules: set[str], wide: bool = False):
    """(test executable -> test files, Python tests, ctest tests, extra build targets, one line per changed file)."""
    included_by, files = scan()
    test_texts = {n: t for n, t in files.items() if test_target(n) and TEST_CASE.search(t)}
    is_test = test_texts.__contains__
    helpers = {n: t for n, t in files.items()
               if n.startswith("tests/") and pathlib.PurePosixPath(n).suffix in HEADER_EXT}
    py_tests = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "tests" / "unit").rglob("test_*.py"))
    fixtures = fixture_targets()
    ctests = ctest_commands()
    tests: set[str] = set()
    python: set[str] = set()
    ctest: set[str] = set()
    why: list[str] = []

    def naming(word: str, ignore_case: bool = False) -> set[str]:
        """The test files that name `word`, directly or through a test helper that names it. When the helper names it
        only in one-line accessors (`inline std::string effectFixture() { ... }`), the test files that include the
        helper and call one of them."""
        hit = (lambda t: word.lower() in t.lower()) if ignore_case else (lambda t: word in t)
        found = {n for n, t in test_texts.items() if hit(t)}
        for helper, text in helpers.items():
            lines = [line for line in text.splitlines() if hit(line)]
            if not lines:
                continue
            users = tests_including({helper}, included_by, is_test, files)
            accessors = [ACCESSOR.match(line) for line in lines]
            if all(accessors):
                calls = [re.compile(rf"\b{re.escape(m.group(1))}\s*\(") for m in accessors]
                users = {u for u in users if any(c.search(test_texts[u]) for c in calls)}
            found |= users
        return found

    def by_ids_and_name(sources: set[str]) -> set[str]:
        """The test files that name an id one of `sources` registers (`.id = "track.menu"`, `addCommand("fx.select"`)
        or that are named after one of them ("Lfo.cpp": test_track_lfo). The program's main() is no test's."""
        sources = {s for s in sources if not DEFINES_MAIN.search(files.get(s, ""))}
        ids = {i for s in sources for i in REGISTERED_ID.findall(files.get(s, ""))}
        found = {t for t, body in test_texts.items() if any(f'"{i}"' in body for i in ids)}
        for source in sources:
            found |= named_after(source, set(test_texts), whole_only=True)
        return found

    def header_less(sources: set[str]) -> set[str]:
        """What src sources with no header of their own (a view that registers itself) select: by_ids_and_name(),
        else the test files named after a word of theirs, else those that include a header from their folder or the
        nearest parent folder that has one."""
        sources = {s for s in sources if not DEFINES_MAIN.search(files.get(s, ""))}
        found = by_ids_and_name(sources)
        for source in sorted(sources) if not found else ():
            found |= named_after(source, set(test_texts))
        for source in sorted(sources) if not found else ():
            folder = pathlib.PurePosixPath(source).parent
            while not found and len(folder.parts) > 1:
                headers = {f for f in files
                           if pathlib.PurePosixPath(f).suffix in HEADER_EXT and f.startswith(f"{folder}/")}
                found = tests_including(headers, included_by, is_test, files)
                folder = folder.parent
        return found

    for name in changed:
        p = pathlib.PurePosixPath(name)
        found: set[str] = set()
        if is_test(name) or (test_target(name) and name not in files):
            found = {name} if name in files else set()  # a deleted test file has nothing left to run
        elif python_test_name(name):
            if (ROOT / name).exists():
                python.add(name)
            why.append(f"{name}: itself")
            continue
        elif name.startswith(("tests/golden/", "tests/bench/")):
            why.append(f"{name}: golden and bench tests are not selected here (ctest -L golden, ctest -L bench)")
            continue
        elif name.startswith(SCAN) and p.suffix in HEADER_EXT | SOURCE_EXT:
            ends: set[str] = set()
            if p.suffix in HEADER_EXT:
                found = tests_including({name}, included_by, is_test, files, ends)
            else:
                sibling = {s for s in (str(p.with_suffix(e)) for e in HEADER_EXT) if s in files}
                for target in sorted(fixtures.get(name, ())):  # a test plug-in or tool: the tests that load it
                    found |= naming(target, ignore_case=True)
                if sibling:
                    found |= tests_including(sibling, included_by, is_test, files, ends)
                elif not found:
                    found = header_less({name})
            if not found:  # no test includes it: the ids and names of its own source and of header-less includers
                own = {name} if p.suffix in SOURCE_EXT else {s for s in (str(p.with_suffix(e)) for e in SOURCE_EXT)
                                                              if s in files}
                found = by_ids_and_name(own | ends) or header_less(ends)
        elif p.suffix in NO_TESTS or p.name == "CMakeLists.txt" or p.suffix == ".cmake" or name.startswith("."):
            why.append(f"{name}: no test reads it")
            continue
        else:  # a tool, a script, a resource, test data: the tests that name it
            py = {t for t in py_tests if p.name in (ROOT / t).read_text(errors="replace")}
            hand = {n for n, (cmd, _) in ctests.items() if f"/{name}" in cmd}
            found = naming(p.name)
            python |= py
            ctest |= hand
            if not found and not py and not hand:
                why.append(f"{name}: no test names it")
                continue
            if py or hand:
                why.append(f"{name}: {len(py)} Python test(s), {len(hand)} ctest test(s) name it")
            if not found:
                continue
        note = ""
        if len(found) > CAP and not wide:
            own = {name} | {str(p.with_suffix(e)) for e in HEADER_EXT}
            direct = {t for t in found if any(t in included_by.get(h, ()) for h in own)}
            narrowed = named_after(name, found) | (direct if len(direct) <= CAP else set())
            if not narrowed and len(p.parts) > 2 and p.parts[0] == "src":  # its own module's tests
                narrowed = {t for t in found if t.startswith(f"tests/unit/{p.parts[1]}/")}
            if narrowed:
                note = f" of {len(found)} (those named after it, including it or of its module; --wide runs all)"
                found = narrowed
        unbuilt = {t for t in found if t.startswith("tests/unit/") and t.split("/")[2] not in modules}
        if unbuilt:
            note += "; not built by this preset: " + ", ".join(sorted(pathlib.PurePosixPath(t).stem for t in unbuilt))
        tests |= found - unbuilt
        if not found and not is_test(name) and not test_target(name):
            why.append(f"{name}: no test reaches it")
            continue
        why.append(f"{name}: {len(found - unbuilt)} test file(s){note}")
    by_target: dict[str, set[str]] = {}
    for t in tests:
        by_target.setdefault(test_target(t), set()).add(t)
    extra = set().union(*(ctests[n][1] for n in ctest)) if ctest else set()
    return by_target, python, ctest, extra, why


# ---- running ------------------------------------------------------------------------------------------------------

def cmake_regex(text: str) -> str:
    return re.sub(r"([\^$.\[\]|()*+?\\])", r"\\\1", text)


def with_env(base, extra: dict[str, str]) -> dict[str, str]:
    """`extra` over `base`; sanitizer option lists (*_OPTIONS) are joined, the module's entries last."""
    env = dict(base)
    for key, value in extra.items():
        env[key] = f"{env[key]}:{value}" if key.endswith("_OPTIONS") and env.get(key) else value
    return env


def reserve_local_worktree() -> None:
    runner = pathlib.Path(os.environ.get("SP16_JOB_RUNNER") or
                          pathlib.Path.home() / "Library/Application Support/hdslave-development/sp16_job.py")
    if not runner.is_file():
        return
    reservation = [sys.executable, "-B", str(runner)]
    # The runner checks its inheritable lock descriptors as well as the environment.
    if os.environ.get("SP16_JOB_LEASES") and subprocess.run(
        [*reservation, "held", "--worktree", str(ROOT)], check=False, close_fds=False
    ).returncode == 0:
        return
    os.environ.setdefault("JOBS", "2")
    os.execv(sys.executable, [*reservation, "run", "--worktree", str(ROOT), "--wait", "--keep-cwd", "--",
                             sys.executable, "-B", __file__, *sys.argv[1:]])


# ---- the test programs -------------------------------------------------------------------------------------------

class Run(typing.NamedTuple):
    """One process: the cases of one test file with `tags`, or part `part` (from 0) of `parts` of them."""
    target: str
    test: str
    env: dict[str, str]
    tags: str
    part: int
    parts: int


class Result(typing.NamedTuple):
    seconds: float
    cases: int
    passed: int
    expected: int  # failed as expected
    problem: str | None  # the output of a run that failed


def run_part(build: pathlib.Path, run: Run, limit: int) -> Result:
    cmd = [str(build / "tests" / run.target), "--filenames-as-tags", "--allow-running-no-tests",
           f"[#{pathlib.PurePosixPath(run.test).stem}]{EXCLUDED_TAGS}{run.tags}"]
    if run.parts > 1:
        cmd += ["--shard-count", str(run.parts), "--shard-index", str(run.part)]
    t0 = time.monotonic()
    try:
        done = subprocess.run(cmd, cwd=build / "tests", env=run.env, stdin=subprocess.DEVNULL, capture_output=True,
                              text=True, errors="replace", timeout=limit)
        text, rc = done.stdout + done.stderr, done.returncode
    except subprocess.TimeoutExpired as e:
        out = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        text, rc = out + f"\nTIMEOUT after {limit} s", -1
    cases = passed = expected = 0
    m = re.findall(r"^All tests passed \(\d+ assertions? in (\d+) test cases?\)", text, re.M)
    if m:  # the last such line: a test's child process can print one of its own
        cases = passed = int(m[-1])
    m = re.findall(r"^test cases:\s*(\d+)(.*)", text, re.M)
    if m:
        def count(what: str) -> int:
            n = re.search(rf"(\d+) {what}", m[-1][1])
            return int(n[1]) if n else 0
        cases, passed, expected = int(m[-1][0]), count("passed"), count("failed as expected")
        if rc == 4 and count("skipped") == cases:  # Catch2's exit status when every case of the part skipped itself
            rc = 0
    return Result(time.monotonic() - t0, cases, passed, expected, text if rc != 0 else None)


def report(target: str, results: list[tuple[Run, Result]]) -> bool:
    """Print one test executable's results; True if any of them failed."""
    expected = sum(r.expected for _, r in results)
    more = f", {expected} expected to fail" if expected else ""
    print(f"  {target}: {len({run.test for run, _ in results})} file(s), {sum(r.passed for _, r in results)} of"
          f" {sum(r.cases for _, r in results)} test cases passed{more}"
          f" ({sum(r.seconds for _, r in results):.1f} s, all parts together)")
    problems = sorted((run.test, run.part, r.problem) for run, r in results if r.problem is not None)
    for test, _, text in problems:
        lines = text.splitlines()
        hits = [i for i, l in enumerate(lines)
                if l.endswith("FAILED:") or "TIMEOUT" in l or "runtime error" in l or "AddressSanitizer" in l]
        print(f"    {pathlib.PurePosixPath(test).stem} FAILED ({len(hits)} failed check(s); the first ones:)")
        for i in hits[:3]:
            print("      " + "\n      ".join(lines[max(0, i - 1):i + 4]))
        if not hits:
            print("      " + "\n      ".join(lines[-15:]))
    return bool(problems)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="*", help="treat these paths as the change")
    ap.add_argument("--base", help="git ref to diff against (default: the nearest merge base with origin/main or "
                                   "upstream/main)")
    ap.add_argument("--preset", default=os.environ.get("PRESET", "headless"))
    ap.add_argument("--jobs", type=int, default=int(os.environ.get("JOBS", "0")) or os.cpu_count() or 4)
    ap.add_argument("--limit", type=int, default=int(os.environ.get("LIMIT", "300")))
    ap.add_argument("--list", action="store_true", help="only print the selection")
    ap.add_argument("--wide", action="store_true", help=f"keep every test file a change reaches (no cap of {CAP})")
    args = ap.parse_args()
    if not args.list and sys.platform == "darwin":
        reserve_local_worktree()
    sys.stdout.reconfigure(line_buffering=True)  # keep our lines in order with cmake's and ctest's

    platform = check_preset(args.preset)
    modules, module_env = unit_modules(platform)
    if args.paths:
        base, changed = "(given paths)", sorted(pathlib.PurePosixPath(p).as_posix() for p in args.paths)
    else:
        base, changed = changed_files(args.base)
    by_target, python, ctest, extra, why = select(changed, modules, args.wide)
    since = base if args.paths else base[:12]
    print(f"quick-tests: {len(changed)} changed file(s) since {since}, preset {args.preset} ({platform})")
    for line in why:
        print(f"  {line}")
    if not by_target and not python and not ctest:
        print("quick-tests: no tests touch this change")
        return 0
    for target in sorted(by_target):
        names = sorted(pathlib.PurePosixPath(t).stem for t in by_target[target])
        print(f"  {target}: {', '.join(names)}")
    for t in sorted(python):
        print(f"  python: {python_test_name(t)}")
    for t in sorted(ctest):
        print(f"  ctest: {t}")
    if args.list:
        return 0

    start = time.monotonic()
    build = ROOT / "build" / args.preset
    if not (build / "build.ninja").exists():  # never configured, or a configure that failed half-way
        run = subprocess.run(["cmake", "--preset", args.preset], cwd=ROOT, capture_output=True, text=True)
        if run.returncode != 0:
            print(f"quick-tests: cmake --preset {args.preset} failed:", *run.stderr.strip().splitlines()[-8:],
                  sep="\n  ")
            return 1
    targets = sorted(set(by_target) | extra)
    if targets:
        log = build / "quick-tests-build.log"
        with open(log, "w") as out:
            rc = subprocess.run(["cmake", "--build", "--preset", args.preset, "-j", str(args.jobs), "--target",
                                 *targets], cwd=ROOT, stdout=out, stderr=subprocess.STDOUT).returncode
        if rc != 0:
            errors = [l for l in log.read_text(errors="replace").splitlines() if "error" in l.lower()]
            print(f"quick-tests: build failed ({log.relative_to(ROOT)}):", *errors[:20], sep="\n  ")
            return 1
        print(f"quick-tests: built {len(targets)} target(s) in {time.monotonic() - start:.0f} s")

    failed = False
    side_by_side, alone = [], []
    for target in sorted(by_target):
        env = with_env(os.environ, module_env.get(target[len("tests_"):], {}))
        for test in sorted(by_target[target]):
            text = (ROOT / test).read_text(errors="replace")
            parts = -(-max(1, len(TEST_CASE.findall(text))) // CASES_A_PART)
            for part in range(parts):
                side_by_side.append((len(text), Run(target, test, env, f"~{SERIAL_TAG}", part, parts)))
            if SERIAL_TAG in text:
                alone.append(Run(target, test, env, SERIAL_TAG, 0, 1))
    side_by_side = [run for _, run in sorted(side_by_side, key=lambda each: -each[0])]
    left = collections.Counter(run.target for run in side_by_side + alone)
    results = collections.defaultdict(list)

    def finished(run: Run, result: Result) -> None:
        nonlocal failed
        results[run.target].append((run, result))
        left[run.target] -= 1
        if left[run.target] == 0:
            failed |= report(run.target, results[run.target])

    t0 = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        started = {pool.submit(run_part, build, run, args.limit): run for run in side_by_side}
        for future in concurrent.futures.as_completed(started):
            finished(started[future], future.result())
    for run in alone:
        finished(run, run_part(build, run, args.limit))
    if by_target:
        print(f"quick-tests: ran {len(side_by_side)} part(s), {max(1, args.jobs)} at a time, and {len(alone)} alone in "
              f"{time.monotonic() - t0:.0f} s")
    names = [python_test_name(t) for t in sorted(python)] + sorted(ctest)
    if names:
        t0 = time.monotonic()
        pattern = "|".join(cmake_regex(n) for n in names)
        run = subprocess.run(["ctest", "--test-dir", str(build), "-R", f"^({pattern})$", "--output-on-failure",
                              "--no-tests=error", "--timeout", str(args.limit)], cwd=ROOT, capture_output=True,
                             text=True)
        summary = next((l for l in run.stdout.splitlines() if "tests passed" in l), f"exit {run.returncode}")
        print(f"  ctest: {summary.strip()} ({time.monotonic() - t0:.1f} s)")
        if run.returncode != 0:
            failed = True
            print("    " + "\n    ".join(run.stdout.splitlines()[-30:]))
    print(f"quick-tests: {'FAILED' if failed else 'passed'} in {time.monotonic() - start:.0f} s")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
