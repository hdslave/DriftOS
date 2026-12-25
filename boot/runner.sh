#!/bin/sh
# The boot launcher's session: shows the menu, starts what was picked, comes back when it ends, and switches the unit off.
#   runner.sh FOLDER      (started by autoexec.sh from the session's folder in RAM; FOLDER is the stick)
#
# From EMBER16's boot/runner.sh, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0: the states, the requests, the bind of
# /root/data, the stick watcher and "USB STOP". From FreeSP16's bootmenu (GPL-3.0-or-later): the power-off handoff, the
# storage checks and the log. Changed for DriftOS: both work together, a loading screen covers a program's start, POWER
# always switches the unit off, and a program can bring Linux 6.12 (src/linux.c).
#
# Rules this file keeps:
#   - The unit's own software (EP085_Main_R) is only ever stopped with SIGKILL, and not while it saves: `bootmenu stop-stock`.
#   - A program never sees the unit's own /root/data: the program's folder on the stick is mounted over it. Each mount is
#     undone once, because a second unmount would take the unit's own partition off.
#   - Three programs in a row that end at once start the unit's own software. There is never a second copy of that.
#   - When the stick is pulled the unit's own software starts.
#   - POWER switched off always switches the unit off. Whatever goes wrong on the way is only logged. Only POWER switched
#     on again keeps the unit on.
STAGE=${0%/*}
STOCK=/root/pdj/EP085_Main_R
PANEL=/dev/subucom_spi0.1
USB_RUN=$1
LOG_RUN="$USB_RUN/data/bootmenu/log.txt"
RAM_LOG="$STAGE/run.log"
UNIT_KEY=sp16
MSG=""; RECEIPT_DIR=""; FLUSH_PID=""; WATCHER_PID=""; APP_STUCK=""; PANEL_DID_NOT_ACT=""; POWER_WENT=""
# The last mount of the folder is the one that is seen. The unit mounts a second partition of the stick over the first.
mounted_source() { awk -v m="$USB_RUN" '$2 == m { d=$1 } END { if (d != "") print d }' /proc/mounts 2>/dev/null; }
DEV=$(mounted_source)
SETSID=$(command -v setsid)
TIMED_READ="" # BusyBox ash has timed reads. Some development shells only have plain read.
# shellcheck disable=SC3045
if (echo probe | read -r -t 1 word) 2>/dev/null; then TIMED_READ=1; fi
export BM_SESSION="$STAGE" # for the launcher's program

echo $$ > "$STAGE/runner.pid"
say() { echo "[runner $(date '+%H:%M:%S')] $*"; }
state() { echo "$*" > "$STAGE/state"; }

# ---- waiting ----
uptime_s() { cut -d. -f1 /proc/uptime; }
nap() { usleep 200000 2>/dev/null || sleep 1; }
# ended SECONDS PID: the status of this child, or 124 when it still runs after that long. within SECONDS COMMAND...: the
# same for a command. It is left behind then: a stick that no longer answers holds whoever waits for it, and POWER must
# not wait with them.
ended() {
  local end i
  end=$(($(uptime_s) + $1)); i=0
  while [ -d "/proc/$2" ]; do
    [ "$(uptime_s)" -le "$end" ] || return 124
    if [ $i -lt 10 ]; then usleep 20000 2>/dev/null || nap; else nap; fi
    i=$((i + 1))
  done
  wait "$2" 2>/dev/null
}
within() {
  local seconds; seconds=$1; shift
  "$@" &
  ended "$seconds" $!
}
# Runs a command that uses the stick, for as long as it takes. A stick that stalls holds it, but not POWER: status 124, and
# POWER_WENT, when that goes off. The session sees to the rest.
patiently() {
  local p rc
  "$@" & p=$!
  while rc=0; ended 4 "$p" || rc=$?; [ "$rc" = 124 ]; do
    ! power_is_off || { POWER_WENT=1; return 124; }
  done
  return "$rc"
}
# Writes everything out. A slow stick gets the time it needs. Status 1: nothing more reached it for 20 seconds.
write_out() {
  local p rc now least idle
  sync & p=$!
  least=""; idle=0
  while rc=0; ended 2 "$p" || rc=$?; [ "$rc" = 124 ]; do
    now=$(awk '/^(Dirty|Writeback):/ { n += $2 } END { print n+0 }' /proc/meminfo)
    if [ -z "$least" ] || [ "$now" -lt "$least" ]; then least=$now; idle=0
    else idle=$((idle + 1)); [ $idle -lt 10 ] || return 1; fi
  done
  return "$rc"
}

# ---- the log ----
# Everything is written to RAM and copied to the stick every 5 seconds, so nothing holds a file on the stick open. The
# sync also writes out what programs have saved.
flush_log() {
  [ -f "$STAGE/gone" ] || [ -f "$STAGE/log_moved" ] && return 0
  grep -q " $USB_RUN " /proc/mounts 2>/dev/null || [ -z "$DEV" ] || return 0
  off=$(cat "$STAGE/run.log.off" 2>/dev/null)
  size=$(wc -c < "$RAM_LOG" 2>/dev/null) || return 0
  if [ "$size" -gt "${off:-0}" ] &&
     tail -c +$((${off:-0} + 1)) "$RAM_LOG" | head -c $((size - ${off:-0})) >> "$LOG_RUN"; then
    echo "$size" > "$STAGE/run.log.off"
  elif [ "$size" -gt 1048576 ]; then # all of it is on the stick, or that takes nothing: start again, or RAM fills up
    true > "$RAM_LOG"; echo 0 > "$STAGE/run.log.off"
  fi
} 2>/dev/null
# The menu is putting an update in its place, by renaming. FAT keeps a name in two entries, and sync writes them in any
# order: a stick that loses its power between them would have a file without a name. The menu writes them itself, in
# order. An update that could not be finished leaves its plan there, so this counts only while the menu runs.
changing_names() {
  [ -f "$USB_RUN/data/bootmenu/update/plan.txt" ] && [ "$(cat "$STAGE/state" 2>/dev/null)" = menu ]
}
start_flush() {
  [ -f "$STAGE/log_moved" ] && return 0
  rm -f "$STAGE/flush.stop" "$STAGE/flush.wake"
  [ -z "$TIMED_READ" ] || mkfifo "$STAGE/flush.wake" 2>/dev/null || :
  ( n=0
    if [ -p "$STAGE/flush.wake" ]; then exec 8<>"$STAGE/flush.wake"; fi
    while kill -0 $$ 2>/dev/null && [ ! -f "$STAGE/flush.stop" ]; do
      if [ -p "$STAGE/flush.wake" ]; then
        # shellcheck disable=SC3045
        read -r -t 1 wake <&8 && break
      else
        sleep 1
      fi
      # EMBER16's USB STOP makes the stick read-only: it asks with release_log, and the log stays in RAM from then on
      if [ -f "$STAGE/release_log" ]; then
        say "USB STOP: the log stays in RAM from here ($RAM_LOG)"
        flush_log; sync
        echo "$RAM_LOG" > "$STAGE/log.path"
        touch "$STAGE/log_moved" "$STAGE/log_moved.watch"
        break
      fi
      n=$((n + 1))
      if [ $((n % 5)) -ne 0 ] || [ -f "$STAGE/flush.stop" ] || changing_names; then continue; fi
      flush_log
      changing_names || sync # the copy can have taken a while
    done ) &
  FLUSH_PID=$!
}
# Wakes an idle logger at once, and waits for a copy in progress, but not for a stick that no longer answers.
stop_flush() {
  [ -n "$FLUSH_PID" ] || return 0
  touch "$STAGE/flush.stop"
  if [ -p "$STAGE/flush.wake" ]; then echo stop 8<>"$STAGE/flush.wake" >&8; fi
  ended 10 "$FLUSH_PID"
  rm -f "$STAGE/flush.wake"; FLUSH_PID=""
}

# ---- the unit's own software ----
stock_pids() { # the running ones; a zombie does not count
  for d in /proc/[0-9]*; do
    [ "$(cat "$d/comm" 2>/dev/null)" = EP085_Main_R ] || continue
    case "$(sed -n 's/^State:[[:space:]]*\(.\).*/\1/p' "$d/status" 2>/dev/null)" in Z|"") continue ;; esac
    echo "${d#/proc/}"
  done
}
stock_running() { [ -n "$(stock_pids)" ]; }
# Asks PID to end. The unit's own software, which a program with exe=official is, only ends in its own way.
ask_to_end() {
  if [ "$(cat "/proc/$1/comm" 2>/dev/null)" = EP085_Main_R ]; then "$STAGE/bin/bootmenu" stop-stock
  else kill "$1" 2>/dev/null; fi
}
# The unit's start-up scripts still run: rcS (a stick that is in at power-on is read inside its udevsettle), rc.local,
# then apl_start, which starts the unit's own software last.
boot_running() { grep -q -E 'rc\.d/rcS|rc\.local|apl_st[a]rt' /proc/[0-9]*/cmdline 2>/dev/null; }
stock_has() { # a file of this name open
  for p in $(stock_pids); do
    for fd in /proc/"$p"/fd/*; do
      # shellcheck disable=SC2254 # a pattern
      case "$(readlink "$fd" 2>/dev/null)" in $1) return 0 ;; esac
    done
  done
  return 1
}
# Waits until the unit has started its own software, 90 s, or 300 s while its start-up scripts still run. Sets WAITED.
wait_for_unit() {
  local from; from=$(uptime_s); WAITED=0
  while ! stock_running && { [ $WAITED -lt 90 ] || { [ $WAITED -lt 300 ] && boot_running; }; }; do
    nap
    [ "${1:-}" != watched ] || [ ! -f "$STAGE/gone" ] || return 1
    WAITED=$(($(uptime_s) - from))
  done
}
# A stick that is in at power-on is read before the unit has started its own software. That would then come up over the
# menu, so wait for it, until it has the controls and the sound open and its set-up of both is done.
# $STAGE/unit-starting is there until it has been seen (or has not come in time): until then the unit starts it itself,
# and nobody else may (stock_needed).
wait_for_stock() {
  local i
  POWER_ON=""
  if stock_running && stock_has "$PANEL" || [ ! -x "$STOCK" ]; then return 0; fi
  stock_running || boot_running || return 0
  POWER_ON=1
  if ! stock_running; then
    say "the unit is starting: waiting for its own software"
    touch "$STAGE/unit-starting"
    wait_for_unit watched || return 0 # the stick was pulled: unit-starting stays, for stock_needed
    rm -f "$STAGE/unit-starting"
    stock_running || { say "it did not start within $WAITED s"; return 0; }
  fi
  # EMBER16's start menu can also be inside the unit. It comes up 3 s after the unit's own software has the panel, unless
  # it finds a session here.
  link_tmp
  i=0; while [ $i -lt 150 ] && stock_running && ! stock_has "$PANEL"; do nap; [ ! -f "$STAGE/gone" ] || return 0; i=$((i + 1)); done
  i=0; while [ $i -lt 10 ] && stock_running && ! stock_has '/dev/snd/pcm*p'; do nap; i=$((i + 1)); done
  say "the menu takes over $(cut -d' ' -f1 /proc/uptime) s after power-on"
}
stop_stock() {
  touch "$STAGE/stock.asked"
  stock_running && "$STAGE/bin/bootmenu" stop-stock
}
# Whether it must be started here. Not while the unit has yet to start it itself (the stick was pulled during power-on),
# and not beside one that was stopped and is not gone yet.
stock_needed() {
  local i
  # (Pulled at once: wait_for_stock had not looked yet.)
  if [ -f "$STAGE/unit-starting" ] || { [ ! -f "$STAGE/stock.asked" ] && boot_running; }; then
    say "the unit is still starting: it starts its own software itself"
    wait_for_unit
    rm -f "$STAGE/unit-starting"
  elif [ -f "$STAGE/stock.asked" ] && stock_running; then
    stop_stock
    i=0; while stock_running && [ $i -lt 50 ]; do nap; i=$((i + 1)); done
  fi
  ! stock_running
}
# What a program started belongs to its group. Nothing of it may run on once /root/data is the unit's own again: it would
# write there.
end_groups() {
  local f
  for f in "$STAGE"/group.*; do
    [ -f "$f" ] || continue
    kill -9 "-${f##*.}" 2>/dev/null
    rm -f "$f"
  done
}
restore_stock() { # the lock: the watcher and the session can both end up here
  local i
  end_groups
  after_app || say "storage is still busy; /root/data stays on the stick"
  mkdir "$STAGE/restore.lock" 2>/dev/null || return 0
  if [ ! -x "$STOCK" ]; then say "$STOCK is missing"
  elif stock_needed; then
    # POWER can have gone off just before the stick was pulled, or just after
    if [ -z "$PANEL_DID_NOT_ACT" ] && power_is_off; then
      say "POWER is off: asking the panel for standby"
      if drives_writable; then write_out; sleep 1; fi # as in standby()
      ask_panel --check-power
    fi
    "$STAGE/bin/bootmenu" screen-off
    say "starting the unit's own software"
    ( cd /root/pdj && exec setsid "$STOCK" </dev/null >/dev/null 2>&1 ) & # it says a lot, so not in the log
    "$STAGE/bin/bootmenu" cursor-off 25 & # no mouse pointer across it
    i=0; while ! stock_running && [ $i -lt 50 ]; do nap; i=$((i + 1)); done # or the other one starts a second copy
  fi
  rm -f "$STAGE/stock.asked"
  rmdir "$STAGE/restore.lock" 2>/dev/null
}
# The session's files where programs (EMBER16's USB STOP) and other launchers look for them. Not before /tmp is in place: see
# autoexec.sh.
link_tmp() {
  [ "$STAGE" != /tmp/bootmenu ] && grep -q ' /tmp tmpfs ' /proc/mounts 2>/dev/null || return 0
  if [ -d /tmp/bootmenu ] && [ ! -L /tmp/bootmenu ]; then # another launcher's session, which has ended
    umount -l /tmp/bootmenu/run 2>/dev/null
    ! grep -q ' /tmp/bootmenu/' /proc/mounts || return 0
    rm -rf /tmp/bootmenu
  fi
  ln -sfn "$STAGE" /tmp/bootmenu
}
# At the end of the session. The next stick can have another launcher, which would put its files behind the link and then
# not find its RAM disk at the place where it looks for it.
unlink_tmp() { [ "$(readlink /tmp/bootmenu 2>/dev/null)" != "$STAGE" ] || rm -f /tmp/bootmenu; }

# ---- storage ----
# A lazy detach can hide a program that still writes, so only once the stick has gone.
# shellcheck disable=SC2120 # standby() gives it a word, through within()
after_app() {
  local claim m failed
  claim="$STAGE/mounts.$$"; failed=0
  if ! mv "$STAGE/mounts" "$claim" 2>/dev/null; then
    # The watcher or the session can be at it already
    m=0; while [ -e "$claim" ] && [ $m -lt 10 ]; do nap; m=$((m + 1)); done
    [ ! -e "$STAGE/mounts" ] && [ ! -e "$claim" ]
    return $?
  fi
  while read -r m; do
    # A program closes the stick so that it can be pulled (USB STOP), perhaps through this folder. The mark for that would
    # go with the folder, and the menu would take it for a stick with an error, which Linux closes too.
    if grep -q " $m ro[, ]" /proc/self/mountinfo 2>/dev/null; then mount -o remount,ro "$USB_RUN" 2>/dev/null; fi
    if [ "${1:-}" != standby ] && [ -f "$STAGE/gone" ]; then
      umount -l "$m" 2>/dev/null
    elif ! umount "$m"; then
      echo "$m" >> "$STAGE/mounts"
      failed=1
      continue
    fi
    echo "runner: $m restored"
  done < "$claim"
  rm -f "$claim"
  return "$failed"
}

# Never stack a new bind or run the official app over storage still owned by the previous app.
release_storage() {
  local i
  end_groups
  [ -f "$STAGE/mounts" ] || [ -e "$STAGE/mounts.$$" ] || return 0
  for i in 1 2 3 4 5; do
    ! patiently after_app || return 0
    [ -z "$POWER_WENT" ] || return 1
    nap # what was just ended can take a moment to go
  done
  MSG="App storage is still busy. Close any open files and try again."
  echo "runner: $MSG"
  return 1
}

# Device names can differ across mounts of the same filesystem. Match its major:minor instead.
boot_volume() {
  awk -v m="$USB_RUN" '$5 == m { id=$3 } END { if (id == "") exit 1; print id }' /proc/self/mountinfo
}
# The processes that use the stick, but the session's own: a helper that a program left behind, a remote shell.
stick_users() {
  # shellcheck disable=SC2046,SC2116 # one line
  { ls -l /proc/[0-9]*/fd; ls -ld /proc/[0-9]*/cwd /proc/[0-9]*/exe; grep -l " $USB_RUN/" /proc/[0-9]*/maps; } 2>/dev/null |
    awk -v m="$USB_RUN" -v data="$(cat "$STAGE/mounts" 2>/dev/null)" -v own=" 1 $$ ${WATCHER_PID:-0} ${FLUSH_PID:-0} $(echo $(stock_pids)) " '
      /^\/proc\/[0-9]+\/fd:$/ { split($0, a, "/"); dir=a[3]; next }
      /^\/proc\/[0-9]+\/maps$/ { split($0, a, "/"); use[a[3]]=1; next }
      {
        at=index($0, " -> "); if (!at) next
        to=substr($0, at+4)
        if (to != m && index(to, m "/") != 1 && (data == "" || (to != data && index(to, data "/") != 1))) next
        pid=dir
        if (match($0, /\/proc\/[0-9]+\/(cwd|exe) -> /)) { split(substr($0, RSTART), a, "/"); pid=a[3] }
        use[pid]=1
      }
      END { for (p in use) if (index(own, " " p " ") == 0) print p }'
}
# Ends them: the program has saved and left by now, and nothing else is allowed to write.
free_stick() {
  local sig p i
  for sig in TERM KILL; do
    # shellcheck disable=SC2046 # a list of numbers
    set -- $(stick_users)
    [ $# -gt 0 ] || return 0
    for p in "$@"; do
      echo "runner: pid $p ($(tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | cut -c1-80 | sed 's/ $//')) still uses the stick: SIG$sig"
      kill -$sig "$p" 2>/dev/null
    done
    i=0; while [ $i -lt 10 ] && [ -n "$(stick_users)" ]; do nap; i=$((i + 1)); done
  done
  return 0
}
unmount_stick() { umount "$USB_RUN" > "$STAGE/unmount-error" 2>&1; }
# The unit mounts autoexec.bin to run it. That can stay behind (seen by EMBER16's authors on 2026-12-18), and its loop
# device has the file open for writing: the stick could then neither be unmounted nor made read-only.
release_image() {
  local device try i
  for try in 1 2 3 4; do # one can be over another, such as the one of a start menu inside the unit
    device=$(awk '$2 == "/mnt/iso" { d=$1 } END { print d }' /proc/mounts)
    [ -n "$device" ] || return 0
    umount /mnt/iso 2>/dev/null || umount -l /mnt/iso || return 0
    # Linux 3.0 refuses while anything else has the device open, and it would keep the file open for good
    i=0
    case "$device" in /dev/loop*)
      until losetup -d "$device" 2>/dev/null || [ ! -e "/sys/block/${device#/dev/}/loop" ] || [ $i -ge 5 ]; do nap; i=$((i + 1)); done ;;
    esac
    echo "runner: a start menu's image was still mounted ($device): released"
  done
}

# ---- power-off ----
drives_writable() { grep -q '^/dev/[^ ]* [^ ]* [^ ]* rw[, ]' /proc/mounts; }
# Asks the panel to cut the power, as often as it takes. MODE as for `bootmenu --standby`. Returns 2 when POWER is back
# on, 1 when the unit is still on after all that.
ask_panel() {
  local rc try switch
  case "${1:-}" in --check-power|--panel-power) switch=1 ;; *) switch="" ;; esac
  for try in 1 2 3 4 5; do
    rc=0
    if [ $try = 1 ]; then "$STAGE/bin/bootmenu" --standby "$@" </dev/null || rc=$?
    # The link the program left running did not do it: with one set up here. The switch is looked at again each time.
    elif [ -n "$switch" ] && [ $try -lt 5 ]; then "$STAGE/bin/bootmenu" --standby --check-power </dev/null || rc=$?
    # It cannot be read any more, or the panel did not act. It was off when this began, and everything is written.
    else "$STAGE/bin/bootmenu" --standby </dev/null || rc=$?; fi
    [ "$rc" != 2 ] || return 2
    [ -n "$switch" ] || [ ! -f "$STAGE/request" ] || return 1
    sleep 1
  done
  return 1
}

# The standby handoff (boot/README.md): the program saved, wrote its receipt and exited with status 76, or POWER is off
# (--check-power). Its storage is released, the log copied a last time, the stick synced and unmounted (never lazily), and
# only then the panel is asked for standby. Nothing that goes wrong on the way keeps the unit on: a stick that cannot be
# released is written out and left mounted, which is how the unit's own software switches off. Only POWER going back on
# ends it (status 2). The watcher ignores the stick going while standby-in-progress is there.
standby() {
  local volume node options panel_rc held writable
  SWITCHED_OFF=1
  [ ! -f "$STAGE/gone" ] || return 1 # the stick was pulled: the session is ending
  # Not `: >`: that ends the shell when it fails, with the unit on. Without the mark the watcher would take the stick for
  # a pulled one and start the unit's own software.
  touch "$STAGE/standby-in-progress" || kill "$WATCHER_PID" 2>/dev/null
  writable=""; ! drives_writable || writable=1
  end_groups
  if [ "${1:-}" = --check-power ]; then echo "runner: standby: POWER is off; releasing $USB_RUN"
  else echo "runner: standby: the app saved and exited; releasing $USB_RUN"; fi
  held=""; node=""; options=""
  if [ -z "$DEV" ] || [ ! -b "$DEV" ] || [ "$(mounted_source)" != "$DEV" ]; then
    held="the stick is not there any more"
    write_out
  else
    # POWER can go back on after the unmount: the session then goes on with the same stick. Never mount a replacement.
    volume=$(boot_volume) && node=$(ls -diL "$DEV" "/sys/dev/block/$volume" 2>/dev/null) || node=""
    # The kernel shows the codepage as cp437 and takes 437.
    options=$(awk -v m="$USB_RUN" '$2 == m && $3 == "vfat" { o=$4 } END { print o }' /proc/mounts | sed 's/codepage=cp/codepage=/')
    within 10 after_app standby || { within 20 free_stick; within 10 after_app standby; } || held="the app's storage is still in use"
    within 5 release_image
    stop_flush
    within 10 flush_log
    write_out || held="the stick does not answer"
    if [ -z "$held" ]; then
      rm -f "$STAGE/unmount-error"
      within 20 unmount_stick || { within 20 free_stick; write_out; within 20 unmount_stick; } ||
        held="cannot unmount: $(cat "$STAGE/unmount-error" 2>/dev/null)"
      write_out
    fi
  fi
  state standby
  if [ -z "$held" ]; then echo "runner: standby: the stick is unmounted; asking the panel for standby"
  else echo "runner: standby: $held; asking the panel for standby with everything written out"; fi
  # A drive can say that it has everything a moment before that is true
  [ -z "$writable" ] || sleep 1
  panel_rc=0
  ask_panel "$@" || panel_rc=$?

  # Still on: POWER went back on, or the panel did not act. The session goes on with its stick.
  if [ "$panel_rc" = 2 ]; then echo "runner: POWER is back on"
  else echo "runner: the panel's standby returned with the unit still on"; fi
  if [ "$(mounted_source)" = "$DEV" ] && [ -b "$DEV" ] ||
     { [ -n "$node" ] && [ -n "$options" ] && [ "$node" = "$(ls -diL "$DEV" "/sys/dev/block/$volume" 2>/dev/null)" ] &&
       { mount -t vfat -o "$options" "$DEV" "$USB_RUN" || mount -t vfat -o rw,noatime,utf8 "$DEV" "$USB_RUN"; } &&
       [ "$(mounted_source)" = "$DEV" ]; }; then
    rm -f "$STAGE/standby-in-progress"
    start_flush
    echo "runner: the boot stick is back; resuming"
    [ "$panel_rc" = 2 ] || return 1
    return 2
  fi
  # Without its stick the session is over. The unit is on, so it gets its own software back.
  [ "$panel_rc" = 2 ] || PANEL_DID_NOT_ACT=1
  touch "$STAGE/runner.done" "$STAGE/gone"
  rm -f "$STAGE/standby-in-progress"
  drop_receipt
  end_loader
  restore_stock
  unlink_tmp
  rm -f "$STAGE/runner.pid"
  exit 1
}

# Whether POWER is off now. Only a switch that this session has seen on counts: a panel that never reads it on says
# nothing about it.
power_is_off() {
  local try rc
  [ -f "$STAGE/power.on" ] || return 1
  for try in 1 2 3; do
    rc=0; "$STAGE/bin/bootmenu" --power </dev/null || rc=$?
    case $rc in 0) return 0 ;; 2) return 1 ;; esac # else it could not be read
    nap
  done
  return 1
}
# The menu notes that POWER is on. Before a program that starts without it (ctl.sh, bootmenu.next), this does. A switch
# that stays off for a second counts from then on too, as at the menu.
power_seen() {
  local rc=0
  [ ! -f "$STAGE/power.on" ] || return 0
  "$STAGE/bin/bootmenu" --power </dev/null || rc=$?
  if [ $rc = 0 ]; then
    sleep 1; "$STAGE/bin/bootmenu" --power </dev/null || rc=$?
    [ $rc != 0 ] || rc=2
  fi
  [ $rc != 2 ] || touch "$STAGE/power.on"
}
# Reads into word what PID says next through file 7. A stick that stalls holds PID, but not POWER: status 1 when it is off.
# It is first looked at after SECONDS, or 4.
next_word() { # PID [SECONDS]
  word=""
  if [ -z "$TIMED_READ" ]; then read -r word <&7; return 0; fi
  # shellcheck disable=SC3045
  ! read -r -t "${2:-4}" word <&7 || return 0
  while [ -d "/proc/$1" ]; do
    ! power_is_off || return 1
    nap
    # shellcheck disable=SC3045
    ! read -r -t 2 word <&7 || return 0
  done
}

# The program has ended with STATUS. Switches the unit off if it asked for that in a complete receipt, or if POWER is off,
# whatever the program did about it. Returns 2 when the program is to go on (POWER is back on), 1 when there was nothing
# to do.
standby_receipt() {
  local ready marker
  ready="${RECEIPT_DIR:-$STAGE/none}/ready"; marker=""
  if [ "$1" = 76 ] && [ -f "$ready" ]; then
    if [ ! -s "$ready" ] && [ ! -e "$ready.panel" ]; then
      if [ -e "$ready.power" ]; then # asked for with POWER, and the program could not hand its panel link over
        [ ! -s "$ready.power" ] || echo "runner: $BM_ID: $(head -c 80 "$ready.power")"
        standby --check-power; return $?
      fi
      standby; return $?
    fi
    # The entire marker line. Command substitution alone discards trailing newlines.
    IFS= read -r marker < "$ready" && [ "$(wc -c < "$ready")" -eq "$((${#marker} + 1))" ] || marker=""
    case "$marker" in
      keep-timer) [ -e "$ready.panel" ] || { standby --keep-timer; return $?; } ;;
      panel-power|panel-software)
        if [ -f "$ready.panel" ] && [ "$(wc -c < "$ready.panel")" -eq 128 ]; then
          standby "--$marker" "$ready.panel"; return $?
        fi ;;
    esac
    echo "runner: $BM_ID: incomplete receipt; POWER decides"
  fi
  power_is_off || return 1
  echo "runner: $BM_ID ended with code $1 and POWER is off"
  standby --check-power
}

# ---- the watcher ----
# After the stick is pulled, the unit's own software starts. It also tells the session (USR1) about a program that is ready
# to be switched off but cannot end, because it hangs on a stick that no longer answers. When the session has died, it does
# the rest itself.
alive() { grep -q . "/proc/$1/cmdline" 2>/dev/null; } # a zombie is not
end_for_session() {
  say "the session has died: the watcher ends it"
  rm -f "$STAGE/standby-in-progress"
  # Without its stick it is restore_stock that asks the panel
  if [ ! -f "$STAGE/gone" ] && power_is_off; then standby --check-power || [ $? = 2 ] || PANEL_DID_NOT_ACT=1; fi
  touch "$STAGE/runner.done"
  restore_stock
  stop_flush
  unlink_tmp
  rm -f "$STAGE/runner.pid" "$STAGE/state"
}
watch_stick() {
  [ -n "$DEV" ] || say "$USB_RUN is not a mounted stick: not watching it"
  ( late=0
    while [ ! -f "$STAGE/runner.done" ]; do
      if [ -n "$DEV" ] && [ ! -f "$STAGE/standby-in-progress" ] && { [ ! -e "$DEV" ] || [ -z "$(mounted_source)" ]; }; then
        # look again: a power-off could have begun between the two
        sleep 1
        [ ! -f "$STAGE/standby-in-progress" ] && [ ! -f "$STAGE/runner.done" ] || continue
        touch "$STAGE/gone"
        say "the stick is gone"
        stop_child
        if alive $$; then restore_stock; else end_for_session; fi
        exit 0
      fi
      if ! alive $$ && [ ! -f "$STAGE/runner.done" ]; then # what it ran goes on until it ends
        cp "$STAGE/watcher.pid" "$STAGE/runner.pid" # for autoexec.sh: the unit is not free yet
        c=$(cat "$STAGE/child.pid" 2>/dev/null)
        if [ -z "$c" ] || ! alive "$c"; then end_for_session; exit 0; fi
      fi
      # The menu, and a program that ended itself (it says why in ready.power), should be gone at once.
      waits=""
      for f in "$STAGE"/power.??????/ready "$STAGE/power.on.hung"; do [ ! -f "$f" ] || waits=1; done
      if [ -n "$waits" ] && [ -f "$STAGE/child.pid" ]; then
        late=$((late + 1)); most=30
        [ ! -f "$STAGE/power.on.hung" ] || most=5
        for f in "$STAGE"/power.??????/ready.power; do [ ! -s "$f" ] || most=5; done
        if [ $late -ge $most ]; then late=0; if alive $$; then kill -USR1 $$; else stop_child; fi; fi
      else
        late=0
      fi
      sleep 1
    done ) &
  WATCHER_PID=$!
  echo $WATCHER_PID > "$STAGE/watcher.pid"
}
stop_child() {
  c=$(cat "$STAGE/child.pid" 2>/dev/null); [ -n "$c" ] || return 0
  ask_to_end "$c"; i=0
  while kill -0 "$c" 2>/dev/null && [ $i -lt 3 ]; do sleep 1; i=$((i + 1)); done
  kill -9 "$c" 2>/dev/null
}
# Waits for the menu or a program and sets rc. 76 when the watcher gave up on it.
wait_for_child() {
  echo "$1" > "$STAGE/child.pid"
  # The stick was pulled, or ctl.sh asked for something, before they could know whom to end
  if [ -f "$STAGE/gone" ]; then stop_child
  elif [ -f "$STAGE/request" ]; then ask_to_end "$1"; fi
  APP_STUCK=""
  wait "$1"; rc=$?
  if [ -n "$APP_STUCK" ]; then
    say "$2 has POWER off but does not end: switching off without it"
    kill -9 "$1" 2>/dev/null; sleep 1; rc=76
  fi
  rm -f "$STAGE/child.pid" "$STAGE/power.on.hung"
}

# ---- a program's folder for its settings ----
# DriftOS was called hdslaveOS-SP16. Settings from then are used until DriftOS has some of its own.
driftos_data_uninitialized() {
  [ -d "$1" ] || return 0
  files=$(find "$1" -type f) || return 1
  # The two lists came with DriftOS 0.0.7
  ! printf '%s\n' "$files" | grep -v -e '/\._[^/]*$' -e '/\.DS_Store$' -e '/MIDI/presets\.tsv$' -e '/Chords/MIDI\.tsv$' | grep -q .
}
choose_app_storage() {
  STORAGE_ID="$BM_ID"
  [ "$BM_ID" = driftos ] || return 0
  if patiently driftos_data_uninitialized "$USB_RUN/$BM_DATA/driftos"; then
    for folder in data hdslaveos-sp16-data; do
      [ -d "$USB_RUN/$folder/hdslaveos-sp16" ] || continue
      BM_DATA=$folder; STORAGE_ID=hdslaveos-sp16; break
    done
  fi
  [ -z "$POWER_WENT" ] || return 1
  if [ "$BM_CONF" = driftos.conf ] && [ ! -e "$USB_RUN/$BM_CONF" ] && [ -f "$USB_RUN/hdslaveos-sp16.conf" ]; then
    BM_CONF=hdslaveos-sp16.conf
  fi
}
bind_data() { # sets DATA_DIR, and RECEIPT_DIR: every program may ask for the power to go off
  DATA_DIR=$STAGE
  RECEIPT_DIR=$(mktemp -d "$STAGE/power.XXXXXX") || RECEIPT_DIR=""
  if [ "$BM_DATA" = none ]; then
    [ "$BM_OFFICIAL_EXE" != 1 ] || return 0 # the unit's own software: those are its own settings
    DATA_DIR=/root/data
  else
    DATA_DIR="$USB_RUN/$BM_DATA"
    if ! patiently mkdir -p "$DATA_DIR" 2>/dev/null; then
      [ -z "$POWER_WENT" ] || return 1
      DATA_DIR="$STAGE/data/$BM_ID"; mkdir -p "$DATA_DIR"
      say "WARNING: cannot write to the stick, so what $BM_NAME saves is lost when it ends"
    elif [ "$BM_ID" = driftos ] || [ ! -f "$BM_DIR/app.ini" ]; then
      patiently mkdir -p "$DATA_DIR/$STORAGE_ID" || [ -z "$POWER_WENT" ] || return 1
    fi
  fi
  [ ! -f "$STAGE/gone" ] || return 1 # the unit's own software is starting: nothing may come over its data now
  if [ "$BM_DATA" != none ] && mount --bind "$DATA_DIR" /root/data; then :
  elif mount -t tmpfs -o size=16m tmpfs /root/data; then
    [ "$BM_DATA" = none ] || say "WARNING: /root/data is a 16 MB RAM disk, so what $BM_NAME saves there is lost when it ends"
  else
    MSG="$BM_NAME cannot start: its data folder could not be opened"
    say "$MSG"; return 1
  fi
  # Not noted, it would stay there under the unit's own software
  if ! echo /root/data >> "$STAGE/mounts"; then
    umount /root/data
    MSG="$BM_NAME cannot start: there is no room in RAM"
    say "$MSG"; return 1
  fi
  [ ! -f "$STAGE/gone" ] || { after_app; return 1; } # pulled in between: the watcher had nothing to undo yet
}

# ---- a program ----
read_conf() {
  [ -f "$1" ] || return 1
  while IFS= read -r line || [ -n "$line" ]; do
    line=$(printf '%s' "$line" | tr -d '\r')
    case "$line" in ''|'#'*) continue;; esac
    key=${line%%=*}; val=${line#*=}
    case "$key" in *[!a-z0-9_]*|'') continue;; esac
    var=$2$(printf '%s' "$key" | tr 'a-z' 'A-Z')
    export "$var=$val"
  done < "$1"
  return 0
}
run_ramdisk() { grep -q " $STAGE/run tmpfs" /proc/mounts || mount -t tmpfs -o size=128m,mode=0755 tmpfs "$STAGE/run" 2>/dev/null; }
# The loading screen (boot/src/load.c) copies the program to RAM and says when it can start. When the program says that
# it reports its first picture, the screen stays up until then.
start_loader() { # sets EXE and LOADER; START_DIR is where the two meet
  LOADER=""; EXE=$BM_EXE; to=""; from=$BM_EXE
  START_DIR=$(mktemp -d "$STAGE/start.XXXXXX") && mkfifo "$START_DIR/out" || { START_DIR=""; return; }
  if [ "$BM_RUN_FROM" = ram ] && [ "$BM_OFFICIAL_EXE" != 1 ]; then
    run_ramdisk
    to="$STAGE/run/$BM_ID.bin"
    if [ -x "$to" ] && [ "$(cat "$to.stamp" 2>/dev/null)" = "$BM_STAMP" ]; then
      from=$to; EXE=$to; to=""
    else
      rm -f "$STAGE"/run/*.bin "$STAGE"/run/*.stamp
    fi
  fi
  ( set -a; . "$STAGE/choice.sh"; BM_EXE=$from; set +a
    exec "$STAGE/bin/bootmenu" load "$to" "$START_DIR" ) </dev/null >"$START_DIR/out" &
  LOADER=$!
  exec 7<"$START_DIR/out"
  next_word $LOADER # POWER is looked at again before the program starts
  exec 7<&-
  if [ "$word" = copied ]; then EXE=$to; echo "$BM_STAMP" > "$to.stamp"
  elif [ -n "$to" ]; then rm -f "$to"; say "no room in RAM: $BM_ID runs from the stick"; fi
}
end_loader() {
  [ -n "$START_DIR" ] || return 0
  touch "$START_DIR/cancel"
  [ -z "$LOADER" ] || ended 5 "$LOADER" || :
  rm -rf "$START_DIR"; START_DIR=""
  [ ! -f "$STAGE/plane.saved" ] || "$STAGE/bin/bootmenu" screen-off
}
run_app() {
  NEXT=menu; MSG=""
  release_storage || return
  choose_app_storage || return
  stop_stock
  if stock_running; then # two of them, or it and a program, would share the panel, the sound and /root/data
    MSG="$BM_NAME cannot start: the unit's own software does not stop"
    say "$MSG"; return
  fi
  power_seen
  bind_data || return
  start_loader
  [ ! -f "$STAGE/gone" ] || { end_loader; return; }
  if power_is_off; then # while it was loading. Not every program looks at the switch as it starts
    end_loader
    wake=0; standby --check-power || wake=$?
    [ "$wake" != 2 ] || NEXT=app
    drop_receipt; return
  fi
  say "start $BM_ID: $EXE"
  state "app $BM_ID"
  t0=$(uptime_s)
  (
    library=""
    cd "$BM_DIR" 2>/dev/null || cd /
    export BOOTMENU_STICK="$USB_RUN" BOOTMENU_APP_ID="$BM_ID" BOOTMENU_APP_DIR="$BM_DIR" BOOTMENU_UNIT=$UNIT_KEY
    export HOME="$DATA_DIR" DISPLAY="${DISPLAY:-:0}"
    unset BM_SESSION
    [ "$STORAGE_ID" = "$BM_ID" ] || export BOOTMENU_STORAGE_ID="$STORAGE_ID"
    [ -z "$RECEIPT_DIR" ] || export BOOTMENU_STANDBY_READY="$RECEIPT_DIR/ready" BOOTMENU_STANDBY_KEEP_TIMER=2
    [ "$BM_FRAME_RECEIPT" != 1 ] || [ -z "$START_DIR" ] || export BOOTMENU_FRAME_READY="$START_DIR/ready"
    # POWER was on when it was read last: a program that finds it off was switched off while it started
    [ ! -f "$STAGE/power.on" ] || export BOOTMENU_POWER_ON=1
    [ -z "$BM_CONF" ] || read_conf "$USB_RUN/$BM_CONF" "$BM_PREFIX"
    while IFS= read -r line; do # env= in app.ini
      case "$line" in *=*) export "$(echo "$line" | sed "s#\${STICK}#$USB_RUN#g; s#\${APP_DIR}#$BM_DIR#g")" ;; esac
    done <<ENV
$BM_ENV
ENV
    if [ -n "$BM_PRELOAD" ] && [ -f "$BM_PRELOAD" ]; then # in RAM, so that it stays when the stick goes
      library="$STAGE/run/$(basename "$BM_PRELOAD")"
      cp "$BM_PRELOAD" "$library" 2>/dev/null || library=$BM_PRELOAD
    fi
    # In a group of its own (end_groups). env: the library is for the program and not for setsid.
    # shellcheck disable=SC2086 # args= is a list of words
    exec $SETSID ${library:+env "LD_PRELOAD=$library"} "$EXE" $BM_ARGS </dev/null
  ) &
  app=$!
  touch "$STAGE/group.$app"
  wait_for_child $app "$BM_ID"
  kill -0 "-$app" 2>/dev/null || rm -f "$STAGE/group.$app" # nothing of it is left
  end_loader
  secs=$(($(uptime_s) - t0))
  say "$BM_ID ended with code $rc after $secs s"
  if [ ! -f "$STAGE/gone" ]; then
    wake=0; SWITCHED_OFF=""
    [ -f "$STAGE/request" ] || standby_receipt "$rc" || wake=$?
    if [ "$wake" = 2 ] && [ "$rc" = 76 ]; then NEXT=app; crashes=0
    elif [ -n "$SWITCHED_OFF" ] || [ -f "$STAGE/request" ]; then crashes=0 # it closed to be switched off, or for ctl.sh
    elif [ "$rc" -ne 0 ] && [ "$rc" -ne 76 ] && [ $secs -lt 10 ]; then
      crashes=$((crashes + 1))
      MSG="$BM_NAME stopped right away (exit code $rc, see data/bootmenu/log.txt)"
      say "$MSG"
      [ $crashes -lt 3 ] || { say "three times in a row: the unit's own software"; NEXT=official; crashes=0; }
    else
      crashes=0
    fi
  fi
  drop_receipt
}
drop_receipt() { [ -z "$RECEIPT_DIR" ] || rm -rf "$RECEIPT_DIR"; RECEIPT_DIR=""; }

# A program that brings Linux 6.12 (src/linux.c). The unit's own Linux loads the other one and is gone. When that program
# ends, the unit restarts and this launcher comes up again. So this only returns when it did not work.
run_linux() {
  local dir pid word off
  NEXT=menu; MSG=""; off=""
  release_storage || return
  stop_stock
  power_seen
  within 5 release_image
  run_ramdisk
  dir=$(mktemp -d "$STAGE/linux.XXXXXX") && mkfifo "$dir/out" || { MSG="$BM_NAME cannot start: no room in RAM"; return; }
  say "start $BM_ID with Linux 6.12"
  state "linux $BM_ID"
  ( set -a; . "$STAGE/choice.sh"; set +a; exec "$STAGE/bin/bootmenu" linux "$USB_RUN" "$dir" ) </dev/null >"$dir/out" &
  pid=$!
  echo $pid > "$STAGE/child.pid"
  exec 7<"$dir/out"
  next_word $pid || off=1
  # From here on it reads POWER itself, and nothing here may ask the panel meanwhile. It does not use the stick until "go"
  if [ "$word" = loaded ]; then
    touch "$dir/panel"
    word=""; read -r word <&7
  fi
  if [ "$word" = ready ]; then # only the jump is left: the last chance for the log
    stop_flush; within 10 flush_log
    if write_out; then touch "$dir/go"; else kill $pid; fi
    next_word $pid 10 || off=1 # it makes the drives read-only, and a stick that stalls holds it up there
  fi
  exec 7<&-
  if [ -n "$off" ]; then
    kill -9 $pid 2>/dev/null
    rm -rf "$dir" "$STAGE/child.pid"
    standby --check-power; return
  fi
  wait_for_child $pid "$BM_ID"
  rm -rf "$dir"
  [ ! -f "$STAGE/gone" ] || return
  [ -n "$FLUSH_PID" ] || start_flush
  if [ "$rc" = 76 ]; then standby --check-power; return; fi
  MSG="$BM_NAME did not start: ${word#failed }"
  say "$MSG"
}

# ---- requests ----
take_request() { # from ctl.sh
  [ -f "$STAGE/request" ] || return 1
  read -r verb spec < "$STAGE/request"; rm -f "$STAGE/request"
  say "request: $verb $spec"
  case "$verb" in
    menu) NEXT=menu ;;
    run) NEXT=run ;;
    official|stock) NEXT=official ;;
    stop) NEXT=idle ;;
    *) say "unknown request"; return 1 ;;
  esac
}
# bootmenu.next: one line, `menu` or a program's id, that a program leaves for the next start of a launcher. One that ends
# in a restart (Linux 6.12) cannot come back to the menu, or go to another program, otherwise. Read once: the file goes
# first. One that cannot be deleted would count at every start, so it does not count at all.
follow_next() {
  local next=""
  # EMBER16 leaves this one beside it when the user went back to the menu on purpose: no countdown. Here there is none then.
  rm -f "$USB_RUN/bootmenu.stay"
  [ -f "$USB_RUN/bootmenu.next" ] || return 0
  read -r next < "$USB_RUN/bootmenu.next"
  next=$(printf '%s' "$next" | tr -d '\r' | cut -c1-64)
  if ! rm -f "$USB_RUN/bootmenu.next" 2>/dev/null || [ -f "$USB_RUN/bootmenu.next" ]; then
    say "bootmenu.next cannot be deleted: ignored"; return 0
  fi
  sync
  MENU_START=again # asked for, so nothing else starts by itself
  case "$next" in ''|menu|*[!A-Za-z0-9_@.-]*) say "bootmenu.next: the menu"; return 0 ;; esac
  say "bootmenu.next: $next"
  NEXT=run; spec=$next; missing=menu
}

# ---- the session ----
say "session $$ for $USB_RUN (${DEV:-no device})"
echo release-log > "$STAGE/runner.caps"
trap 'APP_STUCK=1' USR1 # from the watcher
# autoexec.sh could not open the log on the stick
[ "$(cat "$STAGE/log.path" 2>/dev/null)" != "$RAM_LOG" ] || MSG="This stick is full or write-protected: nothing can be saved on it."
START_DIR=""; crashes=0; SWITCHED_OFF=""
start_flush
watch_stick
wait_for_stock
link_tmp
NEXT=menu; missing=idle; spec=""
MENU_START=plugged-in; [ -z "$POWER_ON" ] || MENU_START=power-on # which of the two countdowns in the settings counts
follow_next
while [ ! -f "$STAGE/gone" ]; do
  if [ -n "$POWER_WENT" ]; then POWER_WENT=""; standby --check-power || :; NEXT=menu; continue; fi
  take_request
  case "$NEXT" in
    menu)
      state menu
      release_storage || [ -z "$POWER_WENT" ] || continue # when it cannot, the menu says so
      rm -f "$STAGE/choice.sh"
      touch "$STAGE/stock.asked" # the menu stops the unit's own software
      "$STAGE/bin/bootmenu" menu --stick "$USB_RUN" --choice "$STAGE/choice.sh" --start "$MENU_START" \
        --power-mark "$STAGE/power.on" --message "$MSG" </dev/null &
      wait_for_child $! menu
      MSG=""; MENU_START=again # a program starts by itself once a session, never again after it or after a choice
      [ $rc -ne 6 ] || { touch "$STAGE/gone"; break; }
      take_request && continue
      if [ $rc -eq 76 ]; then standby --check-power || : # still here: POWER went back on, or the menu asks again
      elif [ $rc -eq 0 ] && . "$STAGE/choice.sh"; then NEXT=$BM_KIND
      else say "the menu ended with code $rc"; NEXT=official; fi ;;
    run)
      rc=0; patiently "$STAGE/bin/bootmenu" choose --stick "$USB_RUN" --choice "$STAGE/choice.sh" "$spec" || rc=$?
      if [ $rc = 0 ] && . "$STAGE/choice.sh"; then NEXT=$BM_KIND
      elif [ $rc = 3 ]; then NEXT=menu # it finishes an update first
      else NEXT=$missing; fi
      missing=idle ;;
    app) run_app ;;
    linux) run_linux ;;
    official)
      if power_is_off; then standby --check-power || :; NEXT=menu; continue; fi # also when the menu crashed over it
      if ! release_storage; then NEXT=menu; continue; fi
      state official; restore_stock; NEXT=idle ;;
    *) state idle; sleep 1 ;;
  esac
done
touch "$STAGE/runner.done"
restore_stock # first: the unit is usable again at once
[ ! -f "$STAGE/gone" ] || wait "$WATCHER_PID" 2>/dev/null # it may be the one that does it
stop_flush
say "the session ended"
unlink_tmp
# Last: a stick that is put in now must not find the log and its offset while this session still writes them
rm -f "$STAGE/runner.pid" "$STAGE/state"
