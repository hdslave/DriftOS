#!/usr/bin/env bash
# Boots the unit build (scripts/unit-build.sh first) for a few seconds under qemu-arm in the toolchain container with the
# djs1000-emulator's hardware shim preloaded: the codec PCMs, the panel's SPI link and its deck
# link stand in for the board. It turns an encoder, taps USB STOP, hits pad 4 and selects a track by touch through
# the deck link, slides on the touch strip, then presses POWER; it checks the log: the panel link answers, the
# controls and the strip arrive, the audio loop ran without xruns, POWER saved and handed the standby to the boot menu
# (the receipt in BOOTMENU_STANDBY_READY, exit status 76; app/StandbyHandoff.h) and the app quit cleanly.
# The default display is Xvfb. The framebuffer mode uses the shim's RGB565 device and sends touch through SPI.
# The test saves a screen capture before standby.
#
#   scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [toolchain image]
#   EMU_UNIT=sp16|djs1000 selects the unit under test (default: sp16).
#   EMU_DISPLAY=x11|fb selects the display (default: x11).
#   EMU_TONE=1 runs the diagnostic tone and checks that it stays on MAIN.
#   EMU_PAD_CHECK=1 checks the saved high pad threshold and sensitivity in the disposable container.
#   EMU_STANDBY=panel checks the SP-16 running-panel handoff with an active-low POWER input.
#   EMU_STANDBY=starting checks POWER switched off between the boot menu and DriftOS's first panel reading.
#   EMU_STANDBY=failing takes the data folder away before POWER: the unit still switches off.
#   EMU_STANDBY=frozen blocks the UI before POWER: the unit still switches off.
#   EMU_STANDBY=alone starts without a boot menu that takes the request: DriftOS asks the panel for the standby itself.
#   EMU_STANDBY=quit leaves by the console, without POWER.
#   EMU_APP_BINARY / EMU_OUTPUT_DIR override the executable or evidence directory. The default executable is the one for
#   the stick, deliverables/unit-armel/driftos: build/unit-armel can hold an older one when another machine built it.
#   EMU_APP_ARGS="--audio_inputs=-1 …" adds arguments to the app's command line.
#
# The emulator checkout is mounted read-only; only its shim/djsdev.c is compiled (against the sysroot's glibc 2.13).
# No firmware is needed. The log is build/emu-smoke/run.log.
set -euo pipefail
job_hook="${SP16_JOB_HOOK:-${HOME:-}/Library/Application Support/hdslave-development/test-job.sh}"
if [ -r "$job_hook" ]; then
    . "$job_hook"
    sp16_test_job "$(cd "$(dirname "$0")/.." && pwd -P)" --colima shared -- "$(cd "$(dirname "$0")" && pwd -P)/${0##*/}" "$@"
fi
emu=$(cd "${1:?usage: scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [image]}" && pwd)
secs=${2:-30}
image=${3:-sp16-toolchain:v2-gcc13}
root=$(cd "$(dirname "$0")/.." && pwd)
app=${EMU_APP_BINARY:-"$root/deliverables/unit-armel/driftos"}
test -x "$app" || { echo "no unit build at $app: run scripts/unit-build.sh first" >&2; exit 1; }
echo "testing $app ($(ls -l "$app" | awk '{ print $6, $7, $8 }'), SHA-256 $( (sha256sum "$app" 2>/dev/null || shasum -a 256 "$app") | cut -c1-12))"
if [ -z "${EMU_APP_BINARY:-}" ]; then
  newer=$(find "$root/src" "$root/cmake" "$root/CMakeLists.txt" -type f -newer "$app" -print -quit)
  [ -z "$newer" ] || echo "note  the source changed after this build: ${newer#"$root"/}. Run scripts/unit-build.sh to test it." >&2
fi
test -f "$emu/shim/djsdev.c" || { echo "no shim/djsdev.c in $emu" >&2; exit 1; }
unit=${EMU_UNIT:-sp16}
case "$unit" in
  sp16) profile=1; main_pcm="ak4458audio,0"; smoke=emu-smoke ;;
  djs1000) profile=0; main_pcm="ak4452audio,1"; smoke=emu-smoke-djs1000 ;;
  *) echo "EMU_UNIT must be sp16 or djs1000" >&2; exit 2 ;;
esac
display=${EMU_DISPLAY:-x11}
case "$display" in x11|fb) ;; *) echo "EMU_DISPLAY must be x11 or fb" >&2; exit 2 ;; esac
standby=${EMU_STANDBY:-allow}
case "$standby" in
  allow|quit) ;;
  panel|starting|failing|frozen|alone) [ "$unit" = sp16 ] || { echo "EMU_STANDBY=$standby requires sp16" >&2; exit 2; } ;;
  *) echo "EMU_STANDBY must be allow, panel, starting, failing, frozen, alone or quit" >&2; exit 2 ;;
esac
out=${EMU_OUTPUT_DIR:-"$root/build/$smoke"}
mkdir -p "$out"
docker run --rm -v "$app":/application:ro -v "$root/scripts/emu-smoke-probe.py":/probe.py:ro -v "$emu":/emu:ro -v "$out":/out -e SECS="$secs" -e TEST_DISPLAY="$display" -e UNIT="$unit" -e PROFILE="$profile" -e STANDBY="$standby" -e TONE="${EMU_TONE:-0}" -e APP_ARGS="${EMU_APP_ARGS:-}" -e HOST_UID="$(id -u)" \
  -e PAD_CHECK="${EMU_PAD_CHECK:-0}" -e HOST_GID="$(id -g)" "$image" bash -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID /out" EXIT
  SYS=/opt/sp16/sysroot; L=$SYS/lib/arm-linux-gnueabi
  arm-linux-gnueabi-gcc -O2 -fPIC -shared -nostdlib -DDJSDEV_SP16="$PROFILE" -mfloat-abi=softfp -marm -o /out/libdjsdev.so \
    /emu/shim/djsdev.c "$L/libdl.so.2" "$L/libc.so.6" "$L/libpthread.so.0"
  mkdir -p /root/data /mnt/emmc /media/usb1 /tmp/bootmenu-power
  rm -f /out/screen.xwd /out/screen.ppm /out/before-touch.ppm /out/Xvfb_screen0 /out/run.log /out/probe.log \
    /out/after-exit.txt
  if [ "$TEST_DISPLAY" = x11 ]; then
    command -v Xvfb >/dev/null || { apt-get update >/dev/null && apt-get install -y --no-install-recommends xvfb >/dev/null; }
    Xvfb :77 -screen 0 800x480x24 -nolisten tcp -fbdir /out >/out/xvfb.log 2>&1 &
    for _ in $(seq 1 50); do [ -e /tmp/.X11-unix/X77 ] && break; sleep 0.1; done
    export DISPLAY=:77
  fi
  tone_arg=
  [ "$TONE" != 1 ] || tone_arg=--test_tone=440
  pad_arg=
  if [ "$PAD_CHECK" = 1 ]; then
    mkdir -p /root/data/driftos/System
    printf "pads.threshold 0 16\npads.sensitivity 0 16\n" >/root/data/driftos/System/settings.txt
    pad_arg=--high-pads
  fi
  mkfifo /tmp/smoke-console
  exec 4<>/tmp/smoke-console
  python3 /probe.py /out --display "$TEST_DISPLAY" --unit "$UNIT" --standby "$STANDBY" ${tone_arg:+--tone} $pad_arg >/out/probe.log 2>&1 &
  probe=$!
  cd /tmp
  export FREESP16_QEMU=$(command -v qemu-arm) FREESP16_QEMU_SYSROOT=$SYS QEMU_CPU=cortex-a9
  app_status=0
  expected_status=76
  power_key=high
  export BOOTMENU_STANDBY_READY=/tmp/bootmenu-power/ready
  case "$STANDBY" in
    panel|starting|failing|frozen) power_key=low; export BOOTMENU_STANDBY_KEEP_TIMER=2 ;;
    alone) power_key=low; expected_status=0; unset BOOTMENU_STANDBY_READY ;;
    quit) expected_status=0 ;;
  esac
  [ "$STANDBY" != starting ] || export BOOTMENU_POWER_ON=1
  case "$STANDBY" in alone) SECS=$((SECS + 40)) ;; frozen) SECS=$((SECS + 80)) ;; esac # for the power cut, or the UI
  timeout "$SECS" qemu-arm -L "$SYS" -E BOOTMENU_UNIT="$UNIT" -E LD_PRELOAD=/out/libdjsdev.so \
    /application --display="$TEST_DISPLAY" --power_key="$power_key" --log_level=debug --console=1 $tone_arg $APP_ARGS <&4 >/out/run.log 2>&1 \
    || app_status=$?
  echo "exit status $app_status" >>/out/run.log
  if [ "$TEST_DISPLAY" = fb ]; then tr -d "\000" </tmp/djsdev-fb0 | wc -c >/out/after-exit.txt; fi # what is still drawn
  if [ "$app_status" -ne "$expected_status" ]; then
    kill "$probe" 2>/dev/null || true
    tail -40 /out/run.log >&2
    cat /out/probe.log >&2
    exit 1
  fi
  if ! wait "$probe"; then
    cat /out/probe.log >&2
    exit 1
  fi
  cat /out/probe.log
  test -f /tmp/bootmenu-power/ready && echo "the standby receipt exists" >>/out/run.log
  test -s /tmp/bootmenu-power/ready.power && sed "s/^/the receipt says: /" /tmp/bootmenu-power/ready.power >>/out/run.log
  rm -f /out/Xvfb_screen0'
log="$out/run.log"
status=0
check() { if grep -qE "$2" "$log"; then echo "ok    $1"; else echo "FAIL  $1"; status=1; fi; }
check "the panel link answers"          '/dev/subucom_spi0.1: reply #1'
if [ "$display" = fb ]; then
  check "the framebuffer is mapped"    '/dev/fb0: mapped'
  screen=screen.ppm
else
  check "a render surface on the X display" 'display X11 800x480'
  screen=screen.xwd
fi
check "the MAIN PCM opens"             "snd_pcm_open\(hw:$main_pcm, playback\) -> null = 0"
check "the PHONES PCM opens"           'snd_pcm_open\(hw:ak4452audio,0, playback\) -> null = 0'
check "the LINE IN PCM opens"          'snd_pcm_open\(hw:ak4452audio,0, capture\) -> null = 0'
if [ "$profile" -eq 1 ]; then
  check "the FILTER SEND PCM opens"    'snd_pcm_open\(hw:ak4452audio,1, playback\) -> null = 0'
  check "the FILTER RETURN PCM opens"  'snd_pcm_open\(hw:ak4452audio,1, capture\) -> null = 0'
else
  if grep -qE 'snd_pcm_open\(hw:(ak4458audio|ak4452audio,1, capture)' "$log"; then
    echo "FAIL  the DJS-1000 opened an SP-16 codec route"; status=1
  fi
  if [ "${EMU_TONE:-0}" != 1 ]; then
    check "MASTER is pressed"          'input: press master'
    check "FX is pressed"              'input: press fx 0'
    check "FX LEVEL is moved"           'input: value fx.level 700'
    check "FX ON is pressed"           'input: press fx.on'
  fi
fi
if [ "$standby" = starting ]; then
  check "POWER is acted on at once"     'POWER key: saving, then standby'
  check "the receipt is written"        'the standby receipt exists'
  check "exit status 76 for the launcher" '^exit status 76$'
  exit $status
fi
if [ "$standby" = frozen ]; then
  check "the time limit ended it"       'the receipt says: switching off took too long'
  check "the receipt is written"        'the standby receipt exists'
  check "exit status 76 for the launcher" '^exit status 76$'
  if grep -q 'POWER key: saving' "$log"; then echo "FAIL  the UI was not frozen"; status=1; fi
  exit $status
fi
check "an encoder turns"                'input: turn sel 3'
check "USB STOP is pressed"             'input: press usb.stop'
check "pad 4 is hit"                    'input: press pad.4 [0-9]+'
check "pad 4 is released"               'input: release pad.4'
check "the touch strip is touched"      'input: touch strip [0-9]+ \(source 3\)'
check "the touch strip is released"     'input: release strip [0-9]+ \(source 3\)'
if [ "$standby" = quit ]; then
  check "the app quits by the console"  'app: quit \(done\)'
  check "an ordinary exit status"       '^exit status 0$'
else
  check "POWER is switched off"         'POWER key: saving, then standby'
  check "the app quits for standby"     'app: quit \(standby\)'
  if grep -qE 'staying on:' "$log"; then echo "FAIL  DriftOS stayed on"; status=1; fi
fi
case "$standby" in
  allow|panel|failing)
    check "the standby is handed over"  'standby: storage checks complete'
    [ "$standby" = allow ] || check "Deck kept the panel running" 'standby: leaving the panel link running'
    [ "$standby" != failing ] || check "the failed writes are in the log" 'Could not write'
    check "the receipt is written"      'the standby receipt exists'
    check "exit status 76 for the launcher" '^exit status 76$' ;;
  alone)
    check "DriftOS switches off itself" 'switching off without it'
    check "an ordinary exit status"     '^exit status 0$' ;;
esac
check "the audio loop ran, no xruns"    'audio: stopped after [1-9][0-9]* periods, 0 xruns'
if [ "$display" = fb ]; then
  drawn=$(tr -dc 0-9 <"$out/after-exit.txt")
  if [ "$standby" = quit ]; then
    if [ "$drawn" = 0 ]; then echo "ok    an ordinary exit clears the screen"
    else echo "FAIL  an ordinary exit leaves its picture ($drawn bytes)"; status=1; fi
  elif [ "${drawn:-0}" -gt 10000 ]; then echo "ok    the picture stays until the power goes"
  else echo "FAIL  the screen went black before the power ($drawn bytes left)"; status=1; fi
fi
if [ -s "$out/$screen" ]; then echo "ok    the screen was saved ($out/$screen)"; else echo "FAIL  no screen"; status=1; fi
exit $status
