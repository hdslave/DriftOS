#!/bin/sh
# Steers the running launcher from a shell on the unit, for developers.
#   ctl.sh status | menu | run ID | official | stop | list | log [LINES] | follow
#
# From EMBER16's boot/ctl.sh, Copyright (C) 2026 the EMBER16 authors, AGPL-3.0. Changed for DriftOS.
S=${0%/*}; [ -f "$S/runner.sh" ] || S=/dev/bootmenu
F=$(cat $S/usb.path 2>/dev/null)
LOG=$S/run.log # the whole session; the stick's data/bootmenu/log.txt is up to 5 seconds behind
die() { echo "ctl: $*" >&2; exit 1; }
runner=$(cat $S/runner.pid 2>/dev/null)
alive() { [ -n "$runner" ] && kill -0 "$runner" 2>/dev/null; }
request() {
  alive || die "the launcher is not running"
  echo "$*" > $S/request
  c=$(cat $S/child.pid 2>/dev/null)
  if [ "$(cat "/proc/$c/comm" 2>/dev/null)" = EP085_Main_R ]; then $S/bin/bootmenu stop-stock # as in runner.sh
  elif [ -n "$c" ]; then
    kill "$c" 2>/dev/null; i=0
    while kill -0 "$c" 2>/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
    kill -9 "$c" 2>/dev/null
  fi
  i=0; while [ -f $S/request ] && [ $i -lt 15 ]; do sleep 1; i=$((i + 1)); done
  echo "ctl: $* -> $(cat $S/state 2>/dev/null)"
}
case "$1" in
  status) echo "launcher: $(alive && cat $S/state || echo "not running"), stick: $F, last program: $(cat "$F/data/bootmenu/last" 2>/dev/null)" ;;
  menu|official|stop) request "$1" ;;
  run) [ -n "$2" ] || die "ctl.sh run ID"; request run "$2" ;;
  list) $S/bin/bootmenu list --stick "$F" ;;
  log) tail -n "${2:-100}" $LOG ;;
  follow) tail -f $LOG ;;
  *) sed -n '3p' "$0" | sed 's/^# *//'; exit 2 ;;
esac
