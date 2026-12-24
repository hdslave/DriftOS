#!/bin/sh
# The boot launcher's session: shows the menu, starts what was picked, and comes back when it ends.
#   runner.sh FOLDER      (started by autoexec.sh from /tmp/bootmenu; FOLDER is the stick)
#
# From EMBER16's boot/runner.sh, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0: the states, the requests, the bind of
# /root/data, the stick watcher and "USB STOP". From FreeSP16's bootmenu (GPL-3.0-or-later): the power-off handoff, the
# storage checks and the log. Changed for DriftOS: both work together, and a loading screen covers a program's start.
#
# Rules this file keeps:
#   - The unit's own software (EP085_Main_R) is only ever stopped with SIGKILL. Its SIGTERM handler can format a partition.
#   - A program never sees the unit's own /root/data: the program's folder on the stick is mounted over it. Each mount is
#     undone once, because a second unmount would take the unit's own partition off.
#   - Three programs in a row that end at once start the unit's own software.
#   - When the stick is pulled the unit's own software starts.
STAGE=/tmp/bootmenu
STOCK=/root/pdj/EP085_Main_R
USB_RUN=$1
LOG_RUN="$USB_RUN/bootmenu.log"
RAM_LOG="$STAGE/run.log"
UNIT_KEY=sp16
MOUNT_MODE=global # this unit's BusyBox has no unshare
MSG=""; RECEIPT_DIR=""; FLUSH_PID=""
DEV=$(awk -v m="$USB_RUN" '$2 == m { print $1; exit }' /proc/mounts)

echo $$ > "$STAGE/runner.pid"
say() { echo "[runner $(date '+%H:%M:%S')] $*"; }
state() { echo "$*" > "$STAGE/state"; }

# ---- the log ----
# Everything is written to RAM and copied to the stick every 5 seconds, so nothing holds a file on the stick open. The
# sync also writes out what programs have saved.
flush_log() {
  [ -f "$STAGE/gone" ] || [ -f "$STAGE/log_moved" ] && return 0
  grep -q " $USB_RUN " /proc/mounts 2>/dev/null || [ -z "$DEV" ] || return 0
  off=$(cat "$STAGE/run.log.off" 2>/dev/null)
  size=$(wc -c < "$RAM_LOG" 2>/dev/null) || return 0
  if [ "$size" -gt "${off:-0}" ]; then
    tail -c +$((${off:-0} + 1)) "$RAM_LOG" | head -c $((size - ${off:-0})) >> "$LOG_RUN" || return 0
    echo "$size" > "$STAGE/run.log.off"
  elif [ "$size" -gt 1048576 ]; then # all of it is on the stick: start again, or RAM fills up
    : > "$RAM_LOG"; echo 0 > "$STAGE/run.log.off"
  fi
} 2>/dev/null
start_flush() {
  [ -f "$STAGE/log_moved" ] && return 0
  rm -f "$STAGE/flush.stop" "$STAGE/flush.wake"
  # BusyBox ash has timed reads. Some development shells only have plain read.
  if (echo probe | read -r -t 1 wake) 2>/dev/null; then mkfifo "$STAGE/flush.wake" 2>/dev/null || :; fi
  ( n=0
    if [ -p "$STAGE/flush.wake" ]; then exec 8<>"$STAGE/flush.wake"; fi
    while kill -0 $$ 2>/dev/null && [ ! -f "$STAGE/flush.stop" ]; do
      if [ -p "$STAGE/flush.wake" ]; then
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
      [ $((n % 5)) -eq 0 ] && [ ! -f "$STAGE/flush.stop" ] && { flush_log; sync; }
    done ) &
  FLUSH_PID=$!
}
stop_flush() {
  touch "$STAGE/flush.stop"
  if [ -p "$STAGE/flush.wake" ]; then echo stop 8<>"$STAGE/flush.wake" >&8; fi
  wait "$FLUSH_PID" 2>/dev/null
  rm -f "$STAGE/flush.wake"
}

# ---- the unit's own software ----
stock_pids() { # the running ones; a zombie does not count
  for d in /proc/[0-9]*; do
    [ "$(cat "$d/comm" 2>/dev/null)" = EP085_Main_R ] || continue
    case "$(sed -n 's/^State:[[:space:]]*\(.\).*/\1/p' "$d/status" 2>/dev/null)" in Z|"") continue ;; esac
    echo "${d#/proc/}"
  done
}
boot_running() { grep -q -E 'rc\.d/rcS|rc\.local|apl_start' /proc/[0-9]*/cmdline 2>/dev/null; }

# The official application has the panel link open: it is past its start-up, and its own set-up of the link is done.
official_has_panel() {
  for p in $(official_pids); do
    for fd in /proc/"$p"/fd/*; do
      [ "$(readlink "$fd" 2>/dev/null)" = /dev/subucom_spi0.1 ] && return 0
    done
  done
  return 1
}
stock_has_panel() {
  for p in $(stock_pids); do
    for fd in /proc/"$p"/fd/*; do
      [ "$(readlink "$fd" 2>/dev/null)" = /dev/subucom_spi0.1 ] && return 0
    done
  done
  return 1
}
# A stick that is in at power-on is read before the unit has started its own software. That would then come up over a
# program, so wait until it has the controls open.
wait_for_stock() {
  [ -x "$STOCK" ] || return 0
  up=$(cut -d. -f1 /proc/uptime 2>/dev/null)
  [ "${up:-999}" -lt 120 ] || boot_running || return 0
  i=0
  while ! stock_has_panel && { [ $i -lt 60 ] || { [ $i -lt 300 ] && boot_running; }; }; do
    sleep 1; i=$((i + 1)); [ -f "$STAGE/gone" ] && return 0
  done
  say "the unit is starting: waited $i s for its own software"
  sleep 1 # let it get to its signal handlers
}
stop_stock() { [ -z "$(stock_pids)" ] || "$STAGE/bin/bootmenu" stop-stock; }
restore_stock() { # the lock: the watcher and the session can both end up here
  after_app || say "storage is still busy; /root/data stays on the stick"
  [ -z "$(stock_pids)" ] || return 0
  [ -x "$STOCK" ] || { say "$STOCK is missing"; return 1; }
  mkdir "$STAGE/restore.lock" 2>/dev/null || return 0
  "$STAGE/bin/bootmenu" screen-off
  say "starting the unit's own software"
  ( cd /root/pdj && exec setsid "$STOCK" </dev/null >/dev/null 2>&1 ) & # it says a lot, so not in the log
  "$STAGE/bin/bootmenu" cursor-off 25 & # no mouse pointer across it
  sleep 1; rmdir "$STAGE/restore.lock" 2>/dev/null; sync
}

# ---- storage and power-off ----
after_app() {
  local claim m failed
  claim="$STAGE/mounts.$$"; failed=0
  if ! mv "$STAGE/mounts" "$claim" 2>/dev/null; then
    [ ! -e "$STAGE/mounts" ]
    return $?
  fi
  while read -r m; do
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
  [ -f "$STAGE/mounts" ] || return 0
  after_app && return 0
  MSG="App storage is still busy. Close any open files and try again."
  echo "runner: $MSG"
  return 1
}

mounted_source() { awk -v m="$USB_RUN" '$2 == m { print $1; exit }' /proc/mounts 2>/dev/null; }

# Device names can differ across mounts of the same filesystem. Match its major:minor instead.
boot_volume() {
  awk -v m="$USB_RUN" '$5 == m { id=$3; count++ } END { if (count != 1) exit 1; print id }' /proc/self/mountinfo
}
standby_mounts_match() {
  local id unreadable file
  id=$(awk -v d="$1" -v expected="$2" -v m="$USB_RUN" '
    $5 == "/" { rootSeen=1 }
    $3 == d || $5 == m { count++; id=$1; if ($3 != d || $5 != m) other=1 }
    END { if (!rootSeen || other || count+0 != expected) exit 1; print id+0 }
  ' /proc/self/mountinfo) || return 1

  # An app helper can outlive its parent in a private mount namespace. It sees separate mount IDs
  # even at the same path. Accept the runner's exact mount before unmount, and none afterwards.
  [ "${MOUNT_MODE:-global}" = ns ] || return 0
  unreadable=$(awk -v d="$1" -v id="$id" 'BEGIN {
    for (i=1; i<ARGC; i++) {
      f=ARGV[i]
      while ((rc=(getline < f)) > 0) {
        seen=1
        if ($3 == d && $1 != id) exit 1
      }
      close(f)
      if (rc < 0) print f
    }
    exit !seen
  }' /proc/[0-9]*/mountinfo) || return 1
  # A process that exited between glob and open no longer holds a mount.
  for file in $unreadable; do [ ! -e "$file" ] || return 1; done
  return 0
}

# The standby handoff (boot/README.md): the app saved, wrote its receipt and exited with status 76. Its storage is
# released, the log copied a last time and the stick synced and unmounted (never lazily); only then is the panel asked
# for standby. Anything that fails leaves the unit on, with the reason in MSG for the menu. The watcher ignores the
# stick going while standby-in-progress is there.
standby() {
  local volume node options panel_rc
  err=""
  : > "$STAGE/standby-in-progress" || return 1
  if [ -z "$DEV" ] || [ ! -b "$DEV" ] || [ -f "$STAGE/gone" ] || [ "$(mounted_source)" != "$DEV" ]; then
    err="The boot stick is not there"
  elif ! after_app standby; then
    err="Could not release the app's storage"
  elif ! volume=$(boot_volume); then
    err="Could not verify the boot stick mount"
  elif ! standby_mounts_match "$volume" 1; then
    err="The boot stick is still mounted elsewhere"
  else
    echo "runner: standby: the app saved and exited; releasing $USB_RUN"
    node=""; options=""
    if [ "${1:-}" = --panel-power ]; then
      # A release after the app quit can wake the same session. Never mount a replacement device.
      node=$(ls -diL "$DEV" "/sys/dev/block/$volume" 2>/dev/null) || node=""
      options=$(awk -v m="$USB_RUN" '$2 == m && $3 == "vfat" { print $4; exit }' /proc/mounts)
    fi
    stop_flush
    flush_log
    # A sync may block while another mount appears or the stick is pulled.
    rm -f "$STAGE/unmount-error"
    if sync && [ -b "$DEV" ] && [ ! -f "$STAGE/gone" ] && [ ! -f "$STAGE/request" ] &&
       [ "$(mounted_source)" = "$DEV" ] && standby_mounts_match "$volume" 1 &&
       umount "$USB_RUN" > "$STAGE/unmount-error" 2>&1; then
      # Keep the watcher paused through the last sync and POWER check, including a possible wake.
      echo standby > "$STAGE/state"
      panel_rc=1
      if sync && [ -b "$DEV" ] && [ ! -f "$STAGE/gone" ] &&
         standby_mounts_match "$volume" 0 && [ ! -f "$STAGE/request" ]; then
        echo "runner: standby: the stick is unmounted; asking the panel for standby"
        panel_rc=0
        "$STAGE/bin/bootmenu" --standby "$@" </dev/null || panel_rc=$?
      else
        echo "runner: standby refused after unmount: sync, mount verification or pending request"
      fi
      if [ "$panel_rc" = 2 ] && [ -n "$node" ] && [ -n "$options" ] &&
         [ "$node" = "$(ls -diL "$DEV" "/sys/dev/block/$volume" 2>/dev/null)" ] &&
         standby_mounts_match "$volume" 0 && mount -t vfat -o "$options" "$DEV" "$USB_RUN" &&
         [ "$(mounted_source)" = "$DEV" ] && standby_mounts_match "$volume" 1; then
        echo "runner: POWER released; boot stick restored, resuming the app"
        rm -f "$STAGE/standby-in-progress"
        start_flush
        return 2
      fi
      echo "runner: the panel's standby returned with the unit still on"
      touch "$STAGE/runner.done"
      rm -f "$STAGE/standby-in-progress" "$STAGE/runner.pid"
      exit 1
    fi
    cat "$STAGE/unmount-error" 2>/dev/null
    start_flush
    err="Could not unmount the boot stick"
  fi
  MSG="$err. The power stays on."
  echo "runner: standby refused: $MSG"
  rm -f "$STAGE/standby-in-progress"
  return 1
}

# Never turn a damaged panel receipt into the legacy, unconditional standby request.
standby_receipt() {
  local ready marker
  ready="$RECEIPT_DIR/ready"
  if [ ! -f "$ready" ]; then
    echo "runner: $BM_ID exited with status 76 but wrote no receipt: no standby"
    return 1
  fi
  if [ ! -s "$ready" ] && [ ! -e "$ready.panel" ]; then standby; return $?; fi
  [ "$UNIT_KEY" = sp16 ] || return 1
  # Require the entire marker line. Command substitution alone discards trailing newlines.
  IFS= read -r marker < "$ready" || return 1
  [ "$(wc -c < "$ready")" -eq "$((${#marker} + 1))" ] || return 1
  case "$marker" in
    keep-timer) [ ! -e "$ready.panel" ] && standby --keep-timer ;;
    panel-power|panel-software)
      [ -f "$ready.panel" ] && [ "$(wc -c < "$ready.panel")" -eq 128 ] || return 1
      standby "--$marker" "$ready.panel" ;;
    *) echo "runner: invalid receipt: no standby"; return 1 ;;
  esac
}

# After the stick is pulled, the unit's own software starts.
watch_stick() {
  [ -n "$DEV" ] || { say "$USB_RUN is not a mounted stick: not watching it"; return; }
  ( while [ ! -f "$STAGE/runner.done" ]; do
      if [ ! -f "$STAGE/standby-in-progress" ] && { [ ! -e "$DEV" ] || [ -z "$(mounted_source)" ]; }; then
        # look again: a power-off could have begun between the two
        sleep 1
        [ ! -f "$STAGE/standby-in-progress" ] && [ ! -f "$STAGE/runner.done" ] || continue
        touch "$STAGE/gone"
        say "the stick is gone"
        stop_child
        restore_stock
        exit 0
      fi
      sleep 1
    done ) &
  echo $! > "$STAGE/watcher.pid"
}
stop_child() {
  c=$(cat "$STAGE/child.pid" 2>/dev/null); [ -n "$c" ] || return 0
  if [ "$(cat "/proc/$c/comm" 2>/dev/null)" != EP085_Main_R ]; then
    kill "$c" 2>/dev/null; i=0
    while kill -0 "$c" 2>/dev/null && [ $i -lt 3 ]; do sleep 1; i=$((i + 1)); done
  fi
  kill -9 "$c" 2>/dev/null
}

# DriftOS was called hdslaveOS-SP16. A stick from then keeps its data folder until DriftOS has one with something in it.
driftos_data_uninitialized() {
  [ ! -L "$1" ] || return 1
  [ ! -e "$1" ] || [ -d "$1" ] || return 1
  for entry in "$1"/* "$1"/.[!.]* "$1"/..?* "$1"/MIDI/* "$1"/MIDI/.[!.]* "$1"/MIDI/..?*; do
    [ ! -L "$entry" ] || return 1
    [ -e "$entry" ] || continue
    case "$entry" in
      "$1"/MIDI) [ -d "$entry" ] || return 1 ;;
      "$1"/.DS_Store|"$1"/._MIDI|"$1"/MIDI/.DS_Store|"$1"/MIDI/._presets.tsv|"$1"/MIDI/presets.tsv)
        [ -f "$entry" ] || return 1 ;;
      *) return 1 ;;
    esac
  done
}
choose_app_storage() {
  STORAGE_ID="$BM_ID"
  [ "$BM_ID" = driftos ] || return 0
  if [ "$BM_DATA" = driftos-data ] && [ -d "$USB_RUN/hdslaveos-sp16-data/hdslaveos-sp16" ] &&
     driftos_data_uninitialized "$USB_RUN/driftos-data/driftos"; then
    BM_DATA=hdslaveos-sp16-data
  fi
  if [ "$BM_DATA" = hdslaveos-sp16-data ]; then STORAGE_ID=hdslaveos-sp16; fi
  if [ "$BM_CONF" = driftos.conf ] && [ ! -e "$USB_RUN/$BM_CONF" ] && [ -f "$USB_RUN/hdslaveos-sp16.conf" ]; then
    BM_CONF=hdslaveos-sp16.conf
  fi
}
bind_data() { # sets DATA_DIR, and RECEIPT_DIR when the program may turn the unit off
  RECEIPT_DIR=""; DATA_DIR=$STAGE
  [ "$BM_DATA" != none ] || return 0
  DATA_DIR="$USB_RUN/$BM_DATA"
  if ! mkdir -p "$DATA_DIR" 2>/dev/null; then
    DATA_DIR="$STAGE/data/$BM_ID"; mkdir -p "$DATA_DIR"
    say "WARNING: cannot write to the stick, so what $BM_NAME saves is lost when it ends"
  elif [ "$BM_ID" = driftos ] || [ ! -f "$BM_DIR/app.ini" ]; then
    mkdir -p "$DATA_DIR/$STORAGE_ID"
  fi
  if mount --bind "$DATA_DIR" /root/data; then
    echo /root/data >> "$STAGE/mounts"
    case "$DATA_DIR" in "$USB_RUN"/*) [ -z "$DEV" ] || RECEIPT_DIR=$(mktemp -d "$STAGE/power.XXXXXX") || RECEIPT_DIR="" ;; esac
  elif mount -t tmpfs -o size=16m tmpfs /root/data; then
    echo /root/data >> "$STAGE/mounts"
    say "WARNING: /root/data is a 16 MB RAM disk, so what $BM_NAME saves there is lost when it ends"
  else
    MSG="$BM_NAME cannot start: its data folder could not be opened"
    say "$MSG"; return 1
  fi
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
# The loading screen (boot/src/load.c) copies the program to RAM and says when it can start. When the program says that
# it reports its first picture, the screen stays up until then.
start_loader() { # sets EXE and LOADER; START_DIR is where the two meet
  LOADER=""; EXE=$BM_EXE; to=""; from=$BM_EXE
  START_DIR=$(mktemp -d "$STAGE/start.XXXXXX") && mkfifo "$START_DIR/out" || { START_DIR=""; return; }
  if [ "$BM_RUN_FROM" = ram ] && [ "$BM_OFFICIAL_EXE" != 1 ]; then
    grep -q " $STAGE/run tmpfs" /proc/mounts || mount -t tmpfs -o size=128m,mode=0755 tmpfs "$STAGE/run" 2>/dev/null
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
  word=""; read -r word < "$START_DIR/out"
  if [ "$word" = copied ]; then EXE=$to; echo "$BM_STAMP" > "$to.stamp"
  elif [ -n "$to" ]; then rm -f "$to"; say "no room in RAM: $BM_ID runs from the stick"; fi
}
end_loader() {
  [ -n "$START_DIR" ] || return 0
  touch "$START_DIR/cancel"
  [ -z "$LOADER" ] || wait "$LOADER"
  rm -r "$START_DIR"; START_DIR=""
  [ ! -f "$STAGE/plane.saved" ] || "$STAGE/bin/bootmenu" screen-off
}
run_app() {
  NEXT=menu; MSG=""
  release_storage || return
  choose_app_storage
  stop_stock
  bind_data || return
  start_loader
  [ ! -f "$STAGE/gone" ] || { end_loader; return; }
  say "start $BM_ID: $EXE"
  state "app $BM_ID"
  t0=$(cut -d. -f1 /proc/uptime)
  (
    cd "$BM_DIR" 2>/dev/null || cd /tmp
    export BOOTMENU_STICK="$USB_RUN" BOOTMENU_APP_ID="$BM_ID" BOOTMENU_APP_DIR="$BM_DIR" BOOTMENU_UNIT=$UNIT_KEY
    export HOME="$DATA_DIR" DISPLAY="${DISPLAY:-:0}"
    [ "$STORAGE_ID" = "$BM_ID" ] || export BOOTMENU_STORAGE_ID="$STORAGE_ID"
    [ -z "$RECEIPT_DIR" ] || export BOOTMENU_STANDBY_READY="$RECEIPT_DIR/ready" BOOTMENU_STANDBY_KEEP_TIMER=2
    [ "$BM_FRAME_RECEIPT" != 1 ] || [ -z "$START_DIR" ] || export BOOTMENU_FRAME_READY="$START_DIR/ready"
    [ -z "$BM_CONF" ] || read_conf "$USB_RUN/$BM_CONF" "$BM_PREFIX"
    while IFS= read -r line; do # env= in app.ini
      case "$line" in *=*) export "$(echo "$line" | sed "s#\${STICK}#$USB_RUN#g; s#\${APP_DIR}#$BM_DIR#g")" ;; esac
    done <<ENV
$BM_ENV
ENV
    if [ -n "$BM_PRELOAD" ] && [ -f "$BM_PRELOAD" ]; then # in RAM, so that it stays when the stick goes
      library="$STAGE/run/$(basename "$BM_PRELOAD")"
      cp "$BM_PRELOAD" "$library" 2>/dev/null || library=$BM_PRELOAD
      export LD_PRELOAD="$library"
    fi
    # shellcheck disable=SC2086 # args= is a list of words
    exec "$EXE" $BM_ARGS </dev/null
  ) &
  child=$!
  echo $child > "$STAGE/child.pid"
  wait $child; rc=$?
  rm -f "$STAGE/child.pid"
  end_loader
  secs=$(($(cut -d. -f1 /proc/uptime) - t0))
  say "$BM_ID ended with code $rc after $secs s"
  [ ! -f "$STAGE/gone" ] || return
  if [ $rc -eq 76 ] && [ ! -f "$STAGE/request" ]; then
    wake=0
    standby_receipt || wake=$?
    [ $wake -eq 2 ] && NEXT=app
  elif [ $rc -ne 0 ] && [ $secs -lt 10 ] && [ ! -f "$STAGE/request" ]; then
    crashes=$((crashes + 1))
    MSG="$BM_NAME stopped right away (exit code $rc, see bootmenu.log)"
    say "$MSG"
    [ $crashes -lt 3 ] || { say "three times in a row: the unit's own software"; NEXT=official; crashes=0; }
  else
    crashes=0
  fi
  [ -z "$RECEIPT_DIR" ] || { rm -rf "$RECEIPT_DIR"; RECEIPT_DIR=""; }
}

# ---- requests from ctl.sh ----
take_request() {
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

# ---- the session ----
say "session $$ for $USB_RUN (${DEV:-no device})"
echo release-log > "$STAGE/runner.caps"
start_flush
wait_for_stock
watch_stick
NEXT=menu; always=""; crashes=0; START_DIR=""
while [ ! -f "$STAGE/gone" ]; do
  take_request
  case "$NEXT" in
    menu)
      state menu
      release_storage # when it cannot, the menu says so
      rm -f "$STAGE/choice.sh"
      "$STAGE/bin/bootmenu" menu --stick "$USB_RUN" --choice "$STAGE/choice.sh" $always --message "$MSG" </dev/null &
      child=$!
      echo $child > "$STAGE/child.pid"
      wait $child; rc=$?
      rm -f "$STAGE/child.pid"
      MSG=""; always=--always # a program that ends comes back to the menu, also when it is the only one
      [ $rc -ne 6 ] || { touch "$STAGE/gone"; break; }
      take_request && continue
      if [ $rc -eq 0 ] && . "$STAGE/choice.sh"; then NEXT=$BM_KIND; else say "the menu ended with code $rc"; NEXT=official; fi ;;
    run)
      if "$STAGE/bin/bootmenu" choose --stick "$USB_RUN" --choice "$STAGE/choice.sh" "$spec" && . "$STAGE/choice.sh"; then
        NEXT=$BM_KIND
      else
        NEXT=idle
      fi ;;
    app) run_app ;;
    official)
      if ! release_storage; then NEXT=menu; continue; fi
      state official; restore_stock; NEXT=idle ;;
    *) state idle; sleep 1 ;;
  esac
done
touch "$STAGE/runner.done"
stop_flush
restore_stock
rm -f "$STAGE/runner.pid" "$STAGE/state"
say "the session ended"
