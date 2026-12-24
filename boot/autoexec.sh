#!/bin/sh
# What the SP-16 runs from the stick: `./autoexec.sh FOLDER`, with this image as the current folder. The unit waits for
# it, so it copies the launcher to RAM, starts runner.sh on its own and ends.
#
# From EMBER16's boot/autoexec.sh, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0. Changed for DriftOS.
F=${1%/}
IMG=$(pwd)
S=${BM_STAGE:-/tmp/bootmenu} # BM_STAGE: the tests
LOG="$F/data/bootmenu/log.txt"
[ -n "$F" ] && [ -d "$F" ] || exit 0
mkdir -p "${LOG%/*}"
if [ -f "$F/bootmenu.log" ]; then mv -f "$F/bootmenu.log" "${LOG%.txt}-before.txt"; fi # where earlier menus had it
# About 8 MB of log at most: this one and the one before
if [ -f "$LOG" ] && [ "$(wc -c < "$LOG")" -gt 4194304 ]; then mv -f "$LOG" "${LOG%.txt}-before.txt"; fi
{
  echo "==== DriftOS $(cat "$IMG/version" 2>/dev/null), $(date '+%Y-%m-%d %H:%M:%S'), $F"
  r=$(cat "$S/runner.pid" 2>/dev/null)
  if [ -n "$r" ] && kill -0 "$r" 2>/dev/null; then echo "autoexec: session $r is running, nothing to do"; exit 0; fi
  if [ -f "$S/run.log" ]; then # what the last session could not write, because the stick was pulled
    echo "---- the end of the last session:"
    tail -c +$(($(cat "$S/run.log.off" 2>/dev/null || echo 0) + 1)) "$S/run.log"
    echo "----"
  fi
  if [ -f "$S/mounts" ]; then # left by a session that was killed; each is undone once
    mv -f "$S/mounts" "$S/mounts.undo"
    while read -r m; do umount -l "$m" && echo "autoexec: undid $m"; done < "$S/mounts.undo"
  fi
  mkdir -p "$S/bin" "$S/run"
  for old in "$S"/*; do
    case ${old##*/} in bin|run|data|plane.saved) ;; *) rm -rf "$old" ;; esac
  done
  if ! cp "$IMG/bootmenu" "$S/bin/bootmenu" || ! cp "$IMG/runner.sh" "$IMG/ctl.sh" "$S/"; then
    echo "autoexec: no room in RAM for the launcher"; exit 0
  fi
  chmod 755 "$S/bin/bootmenu" "$S/runner.sh" "$S/ctl.sh"
  echo "$LOG" > "$S/log.path"
  echo "$F" > "$S/usb.path"
} >> "$LOG" 2>&1
cd /
: > "$S/run.log"; echo 0 > "$S/run.log.off"
if command -v setsid >/dev/null 2>&1; then
  setsid "$S/runner.sh" "$F" </dev/null >> "$S/run.log" 2>&1 &
else
  nohup "$S/runner.sh" "$F" </dev/null >> "$S/run.log" 2>&1 &
fi
exit 0
