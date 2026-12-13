# Ableton Link over the USB-B cable: handoff notes

Status: not built. This page holds what is known, what is not, and two ways to finish it. Written Dec 12 2026 next to
PR 14 (Link peer and route status, USB network driver check), which is the starting point.

## What already works

- Link 4.1.1 is vendored in `third_party/ableton-link` (GPL-2.0-or-later) with asio (BSL-1.0). DriftOS is
  AGPL-3.0-only; they combine under GPLv3 / AGPLv3 section 13. `THIRD_PARTY.md` lists both. No license work needed.
- `src/app/LinkSync` (since Nov 29, commit 6d573d47) is SYNC SOURCE 4 "ABLETON LINK", with LINK SETTING for start/stop.
  It runs on the message thread and publishes an `engine::midi_rt::BeatGrid` through `MidiHub::publishLinkGrid` (a
  SeqLock). The audio thread only reads that grid. Keep it that way: nothing below may touch the audio callback.
- Link's `ScanIpIfAddrs` joins every running IPv4 interface (plus IPv6 link-local on those). So **running interfaces with an
  IPv4 address are discovered automatically**, with no DriftOS code. Ethernet (eth0) works today.
- PR 14 adds: a "ABLETON LINK: n peers, BPM; eth0 ... (Ethernet), usb0 ... (USB)" line in the MIDI status and log, a
  warning when two cables share a subnet, and a one-time log line listing the USB network drivers the kernel has
  (`src/platform/imx6/io/UsbNet.*`, `Imx6Network`).

So the USB-B job is only: **make a network interface appear on the USB-B port, with an address, and make the computer
see it.** Or avoid networking entirely (Route B).

## What the USB-B port is today

- Controller: Epson `s1r72v27_udc`, driven by Pioneer's "gadget2" tree.
- Known gadget modules: `g_midi2` (USB MIDI) and `g_mass_storage2` (MASS STORAGE MODE). DriftOS switches them with
  `/root/pdj/usb_gadget.sh midi probe` / `mass_storage probe`, or `modprobe g_midi2` when the script is missing
  (`src/platform/imx6/io/UsbGadget.*`, `hal::UsbDeviceMode`).
- **No network gadget is known on the unit.** Nobody has checked yet whether `g_ether2`, `g_cdc2`, `g_multi2` or similar
  exist in `/lib/modules`. The log lists matching drivers when Link starts.
- The USB-A host port (fsl-ehci) might carry a USB Ethernet adapter if the kernel has `asix`, `ax88179_178a`,
  `cdc_ether`, `r8152` etc. The same log line lists any matches. That is a different cable from USB-B.

## Step 1: collect facts from the unit (do this first)

Run PR 14's build, set `log_file=1` in `driftos.conf`, and select **UTILITY › SYNC › SYNC SOURCE ›
ABLETON LINK**. Look for `ABLETON LINK: USB network drivers (` in `driftos-data/driftos/logs/driftos.log`.
An empty list only means the known names were absent from the available module indexes and sysfs. A listed
module still needs a compatible controller and driver. To check further from a shell on the unit, run

```sh
uname -a
cat /proc/version
zcat /proc/config.gz 2>/dev/null | grep -E 'USB_GADGET|USB_ETH|USB_G_|RNDIS|CDC|USB_NET|USB_USBNET'
ls /lib/modules/$(uname -r)/ ; find /lib/modules -name '*.ko' | grep -iE 'gadget|g_|ether|cdc|rndis|usbnet'
modinfo /lib/modules/$(uname -r)/*/g_midi2.ko 2>/dev/null || find / -name 'g_midi2.ko' 2>/dev/null
cat /root/pdj/usb_gadget.sh
ls /sys/class/udc/ ; cat /sys/class/udc/*/state
ls /sys/class/net/
```

What decides the route:

| Finding | Meaning |
| --- | --- |
| a `g_ether*`, `g_cdc*`, `g_multi*` or `g_ncm*` module exists | Check controller and module compatibility for Route A |
| `/proc/config.gz` exists and gadget Ethernet is `=m` or `=y` | For `=m`, check that the module is actually installed. For `=y`, check the controller binding. |
| none, but `g_midi2.ko` has a vermagic you can match | Route A with a module built from Pioneer's source |
| vermagic can't be matched, or modules are signed/locked | Route B |

## Route A: a USB network gadget on USB-B

1. **Get a network gadget module.** If none is on the unit, build one from Pioneer's GPL source for the TORAIZ SP-16
   (Pioneer DJ's open source page lists v1.30, Apr 13 2017: `L3.0.35_4.1.0_130816_source.tar.gz.00`-`.05`,
   `L3.0.101_4.1.1_141016_source`, `ltib_patch.tar.gz`, `pioneerdj_tsp_rzx.tar.gz.00/.01`). The gadget2 tree with
   `s1r72v27_udc` should be in the Pioneer part. Build `g_ether` (or `g_cdc`, which gives CDC-ECM plus ACM) against
   that tree with the same config and toolchain, and check `modinfo` vermagic equals the running kernel's exactly.
   The unit's firmware may be newer than v1.30; if vermagic differs, find the matching source drop or stop here.
   Note: Pioneer's composite gadgets may hard-code one function per UDC, so MIDI and network at once may need a
   `g_multi`-style composite. Start with network alone.
2. **Ship it.** Put the `.ko` in the stick package (see `tools/stick-package.py`) and load it with `insmod`, not by
   changing system files. Do not edit `/root/pdj/usb_gadget.sh`; add a third DriftOS mode instead.
3. **Add a USB-B NETWORK mode in DriftOS.** Extend `hal::UsbDeviceMode` with `Network`, teach `usbGadgetCommand` to
   remove `g_midi2` / `g_mass_storage2` and load the network gadget, and keep the existing rule of never switching while
   a host has the storage gadget configured (`usbHostConfigured`). Add it next to MASS STORAGE MODE in the UI. Tests go
   next to the existing `UsbGadget` tests (fake `/sys/module` trees, as `tests/unit/platform_imx6/test_usb_net.cpp`
   does).
4. **Address usb0.** Use a fixed private subnet that cannot clash with eth0, for example SP-16 `10.16.0.1/30`, and give
   the computer `10.16.0.2` with a tiny DHCP responder (busybox `udhcpd` if present, or a small one in
   `base/os/linux/`, like `WiredLease.cpp` does for the client side). **Do not use 169.254/16 on usb0**: eth0 may already
   hold a link-local address, and with two interfaces on 169.254/16 Linux sends unicast out of one route only, so Link's
   measurement fails on the other cable. PR 14's warning catches this.
5. **Computer side.** macOS loads CDC-ECM by itself. Windows needs RNDIS (g_ether's RNDIS config, or `g_multi`) or
   CDC-NCM (Windows 10 2004+ has a built-in NCM driver). Linux takes either. Then Live (or any Link app) sees the SP-16
   with no setup, because Link scans all interfaces on the computer too.
6. **Check.** The status line should read `usb0 10.16.0.1 (USB)` and show 1 peer. Tempo change in Live moves the SP-16;
   start/stop follows with LINK SETTING on.

## Route B: a Link bridge app over the existing USB MIDI cable

No kernel work. A small app on the computer joins Link and talks to DriftOS over the USB MIDI gadget that already
works.

1. **Computer app** (C++ with the same vendored Link, or the `link` Python/JS bindings): joins the session, and every
   ~20 ms sends tempo, beat and phase at a timestamp, plus start/stop.
2. **Wire format:** SysEx with a DriftOS manufacturer-ID placeholder (non-commercial `0x7D` is fine for a private
   protocol). Messages: `PING(t_host)`, `PONG(t_host, t_unit)` to estimate offset and one-way delay (take the minimum
   round trip of the last N), then `GRID(t_host, bpm, beat)` and `TRANSPORT(playing, t_host)`.
3. **DriftOS side:** parse it on the MIDI input thread, map host time to the unit clock with the measured offset, and
   publish the same `BeatGrid` through `MidiHub::publishLinkGrid`. Add it as a variant of SYNC SOURCE 4 (or a new sync
   source) so the audio path is unchanged.
4. **Accuracy:** USB MIDI on full-speed gadgets jitters about 1 ms; smoothing the offset (median of recent pings) keeps
   phase within a few ms, which is usable but not as tight as native Link.

DriftNet for Mac (already a DriftOS companion) is a natural home for the computer app.

## Recommendation

Do Step 1 first; it costs one boot. If a network gadget exists or can be built with matching vermagic, Route A gives
real Link with no app on the computer. Otherwise prototype Route B over USB MIDI and measure its timing.

## Open questions

- Which kernel and firmware version is the unit on now (vs v1.30 source)?
- Does Pioneer's gadget2 tree support any network function, and can it run alongside MIDI?
- Does the stock system already put a link-local address on eth0 (seen indirectly, not confirmed)?
