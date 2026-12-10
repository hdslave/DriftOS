#!/usr/bin/env python3
"""Write the DriftOS Quest pictures to docs/quest/img/.

Run fetch-fonts.sh once, install fontTools (pip install fonttools), then:
    python3 docs/quest/tools/make_images.py                 # every picture
    python3 docs/quest/tools/make_images.py chop.svg        # only the ones named
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pics_connect  # noqa: E402
import pics_side  # noqa: E402
import pics_sound  # noqa: E402
import pics_start  # noqa: E402
import quest_lib  # noqa: E402

JOBS = {**pics_start.JOBS, **pics_sound.JOBS, **pics_connect.JOBS, **pics_side.JOBS}

if __name__ == "__main__":
    only = set(sys.argv[1:])
    unknown = only - set(JOBS)
    if unknown:
        raise SystemExit(f"no such picture: {', '.join(sorted(unknown))} (have: {', '.join(JOBS)})")
    for name, draw in JOBS.items():
        if not only or name in only:
            quest_lib.write(name, draw())
