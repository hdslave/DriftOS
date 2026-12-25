#!/bin/sh
# What the SP-16 runs from the stick: `./autoexec.sh FOLDER`, with this image as the current folder. The unit waits for
# it, so it copies the launcher to RAM, starts runner.sh on its own and ends.
#
# From EMBER16's boot/autoexec.sh, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0. Changed for DriftOS.
F=$(echo "$1" | sed 's#//*#/#g; s#/$##') # behind a hub the unit says /media//sda1
IMG=$(pwd)
[ -n "$F" ] && [ -d "$F" ] || exit 0
# The stick's file table is read into memory first, in the background. The first new file on a full stick makes the kernel
# look through that table for room, 512 bytes at a time: 18 s on a 128 GB stick (seen on an SP-16), with every other write
# waiting. 32 MB cover the table of every usual FAT32 stick. (From /, so that the image can be unmounted meanwhile.)
V=$(awk -v m="$F" '$2 == m { d=$1 } END { print d }' /proc/mounts 2>/dev/null)
if [ -b "$V" ]; then ( cd / && exec dd if="$V" of=/dev/null bs=1048576 count=32 </dev/null >/dev/null 2>&1 ) & fi
# The session's files. With the stick in at power-on this can run before the unit has put its /tmp in place: it copies what
# is there and hides the first one, with all that is still being written in it. /dev stays where it is. runner.sh links
# /tmp/bootmenu to it, where programs look, once /tmp is in place too.
S=/dev/bootmenu; grep -q ' /dev tmpfs ' /proc/mounts 2>/dev/null || S=/tmp/bootmenu
# One at a time: for a stick with two partitions the unit can run this twice at once. The other one waits here, and then
# finds the session below. A folder that was left by one that was killed counts for nothing.
i=0
while ! mkdir "$S.lock" 2>/dev/null; do
  [ $i -lt 90 ] || exit 0
  i=$((i + 1))
  if [ $i -ge 2 ] && ! grep -q autoexec "/proc/$(cat "$S.lock/pid" 2>/dev/null)/cmdline" 2>/dev/null; then rm -rf "$S.lock"
  else sleep 1; fi
done
echo $$ > "$S.lock/pid"
trap 'rm -rf "$S.lock"' EXIT
LOG="$F/data/bootmenu/log.txt"
mkdir -p "${LOG%/*}"
if [ -f "$F/bootmenu.log" ]; then mv -f "$F/bootmenu.log" "${LOG%.txt}-before.txt"; fi # where earlier menus had it
# EMBER16's start menu, which can also be inside the unit, reads this number on a stick and copies the autoexec.bin beside
# it into the unit when it is a newer one. On a stick with this launcher it is left from another. Nothing is to be written
# inside the unit.
case "$F" in /mnt/emmc|/mnt/emmc/*) ;; *) rm -f "$F/bootmenu.version" ;; esac
# About 8 MB of log at most: this one and the one before
if [ -f "$LOG" ] && [ "$(wc -c < "$LOG")" -gt 4194304 ]; then mv -f "$LOG" "${LOG%.txt}-before.txt"; fi
# The menu also comes up from a stick that takes no log, because it is full or write-protected. runner.sh says so there.
( echo >> "$LOG" ) 2>/dev/null || LOG=/dev/null
{
  echo "==== DriftOS $(cat "$IMG/version" 2>/dev/null), $(date '+%Y-%m-%d %H:%M:%S'), $F, $(cut -d' ' -f1 /proc/uptime) s after power-on"
  # A running session keeps the unit. One whose stick was pulled is only finishing: wait for it, or a stick that is put
  # back at once gets no menu. (/tmp/bootmenu: other launchers. A number left in a file can belong to anything by now.)
  for d in "$S" /tmp/bootmenu; do
    r=$(cat "$d/runner.pid" 2>/dev/null); i=0
    while [ -n "$r" ] && kill -0 "$r" 2>/dev/null && grep -q bootmenu "/proc/$r/cmdline" 2>/dev/null; do
      if [ $i -ge 60 ] || { [ $i -ge 3 ] && [ ! -f "$d/gone" ] && [ ! -f "$d/stick_gone" ]; }; then
        echo "autoexec: session $r is running, nothing to do"; exit 0
      fi
      [ $i -gt 0 ] || echo "autoexec: session $r is still ending, waiting for it"
      sleep 1; i=$((i + 1))
    done
  done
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
  rm -f "$S/bin/bootmenu" # the last session's may still run (cursor-off), and a running file cannot be written
  if ! cp "$IMG/bootmenu" "$S/bin/bootmenu" || ! cp "$IMG/runner.sh" "$IMG/ctl.sh" "$S/"; then
    echo "autoexec: no room in RAM for the launcher"; exit 0
  fi
  chmod 755 "$S/bin/bootmenu" "$S/runner.sh" "$S/ctl.sh"
  if [ "$LOG" = /dev/null ]; then echo "$S/run.log"; else echo "$LOG"; fi > "$S/log.path"
  echo "$F" > "$S/usb.path"
} >> "$LOG" 2>&1
cd /
: > "$S/run.log"; echo 0 > "$S/run.log.off"
if command -v setsid >/dev/null 2>&1; then
  setsid "$S/runner.sh" "$F" </dev/null >> "$S/run.log" 2>&1 &
else
  nohup "$S/runner.sh" "$F" </dev/null >> "$S/run.log" 2>&1 &
fi
i=0; while [ ! -s "$S/runner.pid" ] && [ $i -lt 20 ]; do usleep 100000 2>/dev/null || sleep 1; i=$((i + 1)); done
exit 0
