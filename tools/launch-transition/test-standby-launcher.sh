#!/bin/sh
# Test the patched launcher's cleanup and receipt handling without mounting anything.
set -eu
launcher=${1:?pass the patched boot menu image/launcher.sh}
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
MOUNT_MODE=global
USB_RUN=/stick
RECEIPT_DIR=$STAGE
UNIT_KEY=sp16
BM_ID=driftos

# Load the actual runner functions, substituting a fixture for the kernel mount list.
sed -n '/^after_app()/,/^# After the stick is pulled/p' "$launcher" |
  sed 's|/proc/|"$STAGE/proc"/|g' > "$STAGE/functions"
. "$STAGE/functions"

fail() { echo "FAIL $*" >&2; exit 1; }
umount() {
  echo "$*" >> "$STAGE/calls"
  [ "$1" = -l ] || [ "$1" != /root/data ] || [ "$busy" = 0 ]
}
busy=1
printf '%s\n' /root/data /root/gui > "$STAGE/mounts"
after_app standby && fail "busy data allowed standby"
[ "$(cat "$STAGE/mounts")" = /root/data ] || fail "wrong mount retained"
after_app && fail "normal cleanup hid the busy mount"
release_storage && fail "storage still busy before next launch"
grep -q '^-l ' "$STAGE/calls" && fail "lazy detach with the stick present"
busy=0
release_storage || fail "retry after writer closed"
[ ! -e "$STAGE/mounts" ] || fail "stale mount list"
[ "$(grep -c '^/root/gui$' "$STAGE/calls")" = 1 ] || fail "GUI bind released twice"
echo /root/data > "$STAGE/mounts"
busy=1
touch "$STAGE/gone"
after_app
grep -q '^-l /root/data$' "$STAGE/calls" || fail "removal cleanup"
rm "$STAGE/gone"
echo "PASS busy storage stays visible until release, removal cleanup still works"

mkdir -p "$STAGE/proc/self" "$STAGE/proc/1" "$STAGE/proc/2"
table="$STAGE/proc/self/mountinfo"
: > "$table"
standby_mounts_match 8:1 0 && fail "empty mount list accepted as unmounted"
echo '1 0 0:1 / / rw - tmpfs rootfs rw' > "$table"
standby_mounts_match 8:1 0 || fail "verified unmount"
echo '2 1 8:1 / /stick rw - vfat /dev/sda1 rw' >> "$table"
standby_mounts_match 8:1 1 || fail "single boot mount"
MOUNT_MODE=ns
cp "$table" "$STAGE/proc/1/mountinfo"
cp "$table" "$STAGE/proc/2/mountinfo"
standby_mounts_match 8:1 1 || fail "runner's own mount seen by another process"
sed 's/^2 /7 /' "$table" > "$STAGE/proc/2/mountinfo"
standby_mounts_match 8:1 1 && fail "private copy at the same path allowed standby"
head -1 "$table" > "$STAGE/proc/1/mountinfo"
cp "$STAGE/proc/1/mountinfo" "$table"
standby_mounts_match 8:1 0 && fail "private mount after runner unmount"
rm "$STAGE/proc/2/mountinfo"
standby_mounts_match 8:1 0 || fail "private mount gone"
echo "PASS a private mount blocks standby until its owner exits"
echo '2 1 8:1 / /stick rw - vfat /dev/sda1 rw' >> "$table"
echo '3 1 8:1 / /alias rw - vfat /dev/alias rw' >> "$table"
standby_mounts_match 8:1 1 && fail "extra mount accepted"
echo "PASS empty and duplicate mount lists block standby"

standby() { printf '%s' "$*" > "$STAGE/panel"; }
reject() {
  rm -f "$STAGE/panel"
  standby_receipt && fail "invalid receipt accepted"
  [ ! -e "$STAGE/panel" ] || fail "invalid receipt reached panel"
}
: > "$STAGE/ready"
standby_receipt
[ -f "$STAGE/panel" ] && [ ! -s "$STAGE/panel" ] || fail "legacy standby"
echo keep-timer > "$STAGE/ready"
standby_receipt
[ "$(cat "$STAGE/panel")" = --keep-timer ] || fail "timer handoff"
echo panel-power > "$STAGE/ready"
reject
dd if=/dev/zero of="$STAGE/ready.panel" bs=128 count=1 2>/dev/null
for kind in panel-power panel-software; do
  printf '%s\n' "$kind" > "$STAGE/ready"
  standby_receipt
  [ "$(cat "$STAGE/panel")" = "--$kind $STAGE/ready.panel" ] || fail "$kind"
  printf '%s\n\n' "$kind" > "$STAGE/ready"
  reject
  printf '%s' "$kind" > "$STAGE/ready"
  reject
done
: > "$STAGE/ready"
reject
echo "PASS only complete standby receipts reach the panel"
