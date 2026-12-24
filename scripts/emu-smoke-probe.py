"""Exercise the public emulator's panel and inspect its audio and lamp packets."""

import argparse
import os
import re
import socket
import struct
import time
from pathlib import Path


def connect(log, seconds):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if log.exists() and b"/dev/subucom_spi0.1: reply #1" in log.read_bytes():
            try:
                return socket.create_connection(("127.0.0.1", 7310), timeout=0.2)
            except OSError:
                pass
        time.sleep(0.1)
    raise SystemExit("The shim did not receive a panel frame")


class DeckLink:
    def __init__(self, sock, mute_offset):
        self.sock = sock
        self.mute_offset = mute_offset
        self.pending = bytearray()
        self.peaks = [0.0, 0.0]
        self.frames = [0, 0]
        self.muted = False
        self.lamps = bytes(128)
        self.lamp_packets = 0

    def send(self, command):
        self.sock.sendall(command.encode("ascii") + b"\n")

    def read(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            try:
                data = self.sock.recv(32768)
            except TimeoutError:
                continue
            if not data:
                return False
            self.pending.extend(data)
            self.parse()
        return True

    def parse(self):
        used = 0
        while len(self.pending) - used >= 8:
            kind, stream, n, rows, width = struct.unpack_from("<cBHHH", self.pending, used)
            lengths = {b"S": rows * width * 4, b"L": 128, b"A": n * 8, b"P": n, b"T": n, b"M": n}
            size = lengths[kind]
            start = used + 8
            if len(self.pending) < start + size:
                break
            if kind == b"A":
                values = struct.iter_unpack("<f", self.pending[start : start + size])
                peak = max((abs(v) for (v,) in values), default=0)
                self.peaks[stream] = max(self.peaks[stream], peak)
                self.frames[stream] += n
            elif kind == b"L":
                self.lamps = bytes(self.pending[start : start + size])
                self.lamp_packets += 1
                self.muted |= bool(self.lamps[self.mute_offset] & 1)
            used = start + size
        del self.pending[:used]


def wait_for(link, check, message, seconds=3):
    deadline = time.monotonic() + seconds
    while not check():
        # The app may close the link right after what is waited for.
        if (time.monotonic() >= deadline or not link.read(0.1)) and not check():
            raise AssertionError(message)


def console(command):
    with Path("/tmp/smoke-console").open("w") as stream:
        stream.write(command + "\n")


def screenshot(link, path):
    console(f"shot {path}")
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        link.read(0.1)
        if path.exists():
            raw = path.read_bytes()
            header = raw.split(b"\n", 3)
            if len(header) == 4 and header[0] == b"P6":
                width, height = map(int, header[1].split())
                if len(header[3]) == width * height * 3:
                    return width, height, header[3]
    raise AssertionError(f"No complete screenshot at {path}")


def track_two_pixels(screen):
    width, height, pixels = screen
    x0, x1 = 194 * width // 800, 364 * width // 800
    y0, y1 = 324 * height // 480, 394 * height // 480
    return b"".join(pixels[(y * width + x0) * 3 : (y * width + x1) * 3] for y in range(y0, y1))


def tempo(link, out):
    log = out / "run.log"
    offset = log.stat().st_size
    console("engine")
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        link.read(0.1)
        match = re.search(rb"blocks [1-9]\d*, (?:playing|stopped), ([0-9.]+) bpm", log.read_bytes()[offset:])
        if match:
            return float(match[1])
    raise AssertionError("The engine did not report its running tempo")


def button(link, log, byte, bit, control, down):
    offset = log.stat().st_size
    edge = "press" if down else "release"
    expected = f"input: {edge} {control} ".encode()
    link.send(f"bit {byte} {bit} {int(down)}")
    wait_for(link, lambda: expected in log.read_bytes()[offset:], f"{control} {edge} did not reach DriftOS")


def tap(link, log, byte, bit, control):
    # Wait for both edges. With QEMU load, two short pulses can otherwise read as one held key.
    for down in (True, False):
        button(link, log, byte, bit, control, down)


def dj_interrupts_back(link, log):
    # This launcher session defers BACK while it waits for the two-second shortcut.
    offset = log.stat().st_size
    button(link, log, 1, 2, "back", True)
    button(link, log, 2, 0, "shift", True)
    tap(link, log, 5, 6, "livesampling")
    wait_for(link, lambda: link.lamps[0x6B] & 0x03, "LIVE SAMPLING did not open")
    link.read(2.2)
    assert b"shift+back held" not in log.read_bytes()[offset:], "DJ key failed to cancel boot menu hold"
    button(link, log, 1, 2, "back", False)
    button(link, log, 2, 0, "shift", False)
    link.read(0.2)
    assert link.lamps[0x6B] & 0x03, "Deferred BACK closed LIVE SAMPLING"
    print("LIVE SAMPLING cancelled the pending SHIFT + BACK shortcut", flush=True)


def dj_section(link, out):
    log = out / "run.log"
    link.send("word 0x58 512")
    link.read(0.35)
    base = tempo(link, out)
    link.send("word 0x58 1023")
    link.read(0.35)
    assert abs(tempo(link, out) - base * 1.06) <= 0.1, "TEMPO failed to change the running tempo"
    tap(link, log, 6, 4, "tempo.range")
    assert abs(tempo(link, out) - base * 1.10) <= 0.1, "TEMPO RANGE failed to change the range"
    tap(link, log, 6, 3, "tempo.reset")
    assert abs(tempo(link, out) - base) <= 0.1, "TEMPO RESET failed to restore the base"
    wait_for(link, lambda: link.lamps[0x68] & 0xC0, "TEMPO RESET lamp is dark")
    tap(link, log, 6, 5, "sync")
    wait_for(link, lambda: link.lamps[0x6A] & 0x03, "SYNC lamp is dark")
    link.send("word 0x58 0")
    tap(link, log, 6, 3, "tempo.reset")
    assert abs(tempo(link, out) - base) <= 0.1, "Fader changed the stored tempo during SYNC"
    tap(link, log, 6, 5, "sync")
    wait_for(link, lambda: not link.lamps[0x6A] & 0x03, "SYNC lamp did not turn off")
    wait_for(link, lambda: abs(tempo(link, out) - base * 0.90) <= 0.1, "Fader missed SYNC handback")
    link.send("word 0x58 512")
    wait_for(link, lambda: abs(tempo(link, out) - base) <= 0.1, "Returning to centre changed the base")
    master = bool(link.lamps[0x6A] & 0x0C)
    tap(link, log, 6, 6, "master")
    wait_for(link, lambda: bool(link.lamps[0x6A] & 0x0C) != master, "MASTER did not toggle MIDI clock out")
    tap(link, log, 5, 7, "fx")
    link.send("word 0x5a 700")
    tap(link, log, 6, 7, "fx.on")
    tap(link, log, 5, 6, "livesampling")
    wait_for(link, lambda: link.lamps[0x6B] & 0x03, "LIVE SAMPLING did not open")
    print("TEMPO, RANGE/RESET, SYNC, MASTER and LIVE SAMPLING responded", flush=True)


def pad_response(link, log, high):
    # The same two raw pressures on both panel maps. One falls below the raised threshold.
    offset = log.stat().st_size
    link.send("pad 3 205 400")
    link.read(0.2)
    link.send("pad 3 0 0")
    link.read(0.2)
    link.send("pad 3 416 400")
    link.read(0.2)
    link.send("pad 3 0 0")
    releases = 1 if high else 2
    wait_for(link, lambda: log.read_bytes()[offset:].count(b"input: release pad.4 ") >= releases,
             "Missing pad release")
    velocities = re.findall(rb"input: press pad.4 (\d+)", log.read_bytes()[offset:])
    expected = [b"89"] if high else [b"7", b"45"]
    assert velocities == expected, f"Pad response {velocities}, expected {expected}"
    print(f"Pad threshold and sensitivity produced {velocities}", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--unit", choices=("sp16", "djs1000"), default="sp16")
    parser.add_argument("--standby", default="allow",
                        choices=("allow", "panel", "starting", "failing", "frozen", "alone", "quit"))
    parser.add_argument("--tone", action="store_true")
    parser.add_argument("--high-pads", action="store_true")
    parser.add_argument("--display", choices=("x11", "fb"), default="x11")
    args = parser.parse_args()
    with connect(args.out / "run.log", 15) as sock:
        sp16 = args.unit == "sp16"
        link = DeckLink(sock, 0x66 if sp16 else 0x6C)
        if args.standby == "starting":
            # The switch reads off from the first frame, and the launcher had seen it on.
            link.read(8)
            assert b"POWER key: saving, then standby" in (args.out / "run.log").read_bytes(), "POWER was missed"
            print("POWER switched off while DriftOS started was acted on", flush=True)
            return
        link.read(2)
        if not sp16:
            wait_for(link, lambda: link.lamp_packets and not link.lamps[0x6C] & 0x05,
                     "DJS startup or mute flag stayed set")
        pad_response(link, args.out / "run.log", args.high_pads)
        usb_stop = "tap 5 6" if sp16 else "tap 1 0"
        for command in (
            "enc 0 3", usb_stop, "pad 3 900 400", "pad 3 0 0",
            "strip 40", "strip 90", "strip -1",
        ):
            link.send(command)
            link.read(0.25)
        if args.display == "fb":
            link.read(0.75)
            before = screenshot(link, args.out / "before-touch.ppm")
        # On HOME, track 2 spans x=194..363 and y=324..393.
        link.send("touch 1 250 350")
        link.read(0.25)
        link.send("touch 0 250 350")
        link.read(0.35)
        if args.display == "fb":
            after = screenshot(link, args.out / "screen.ppm")
            assert track_two_pixels(after) != track_two_pixels(before), "SPI touch did not select track 2"
            print("SPI touch selected track 2 on the framebuffer", flush=True)
        assert all(link.frames), f"Missing an output stream: {link.frames}"
        print(f"MAIN and PHONES delivered {link.frames} frames, peaks {link.peaks}", flush=True)
        if args.tone:
            assert 0.055 <= link.peaks[0] <= 0.070, f"Unexpected MAIN diagnostic tone: {link.peaks[0]}"
            assert link.peaks[1] < 0.0001, f"Diagnostic tone leaked into PHONES: {link.peaks[1]}"
            for pair in range(1, 4) if sp16 else ():
                link.send(f"out {pair}")
                link.read(0.4)  # Drain the previous pair's queued audio.
                link.peaks = [0.0, 0.0]
                link.frames = [0, 0]
                link.read(0.45)
                assert link.frames[0] and link.peaks[0] < 0.0001, f"Tone leaked into output pair {pair + 1}"
            print("MAIN tone stayed on MAIN", flush=True)
        elif not sp16:
            dj_section(link, args.out)
        if not sp16 and args.standby == "quit":
            dj_interrupts_back(link, args.out / "run.log")
        if args.display == "x11":
            (args.out / "screen.xwd").write_bytes((args.out / "Xvfb_screen0").read_bytes())
        link.muted = False
        if args.standby == "quit":
            console("quit")
            return
        if args.standby == "failing":
            data = Path("/root/data/driftos")
            data.rename("/root/data/gone")
            data.write_text("not a folder\n")
        if args.standby == "frozen":
            os.mkfifo("/tmp/frozen")
            console("shot /tmp/frozen")  # nobody reads it: the UI thread waits for ever
            link.read(1)
        if sp16:
            # The switch stays where it is put. Hold the idle level through debounce first.
            idle, off = (0, 1) if args.standby == "allow" else (1, 0)
            link.send(f"bit 5 4 {idle}")
            link.read(0.25)
            link.send(f"bit 5 4 {off}")
        else:
            link.send("tap 5 4")
        receipt = Path("/tmp/bootmenu-power/ready")
        if args.standby == "frozen":
            # 30 seconds after the last write to a disk. Other jobs on this machine write too: a minute at the latest.
            deadline = time.monotonic() + 75
            while time.monotonic() < deadline and not receipt.exists():
                if not link.read(0.2):
                    break
            assert receipt.exists() and receipt.read_bytes() == b"", "A frozen DriftOS kept the unit on"
            print("POWER ended a DriftOS whose UI hangs", flush=True)
            return
        if args.standby == "allow":
            wait_for(link, lambda: link.muted, "The panel did not receive HardMute after POWER", 15)
            print("Panel received HardMute after POWER", flush=True)
            return
        if args.standby == "alone":
            wait_for(link, lambda: link.lamps[0x67] & 1, "DriftOS did not ask the panel for the standby", 15)
            assert not link.lamps[0x66] & 1 and any(link.lamps[1:102]), "The standby frame changed the lamps or the mute"
            print("DriftOS asked for the standby itself, with the lamps as they were", flush=True)
            return
        wait_for(link, receipt.with_suffix(".panel").exists, "Missing physical POWER receipt", 15)
        link.read(2)
        assert not link.muted, "POWER introduced HardMute"
        assert receipt.read_bytes() == b"panel-power\n", "Missing physical POWER receipt"
        frame = receipt.with_suffix(".panel").read_bytes()
        assert len(frame) == 128 and frame[0] == 2 and any(frame[1:102]), "Missing panel lamps"
        assert not frame[102] & 1, "POWER introduced HardMute"
        assert not frame[103] & 1, "Sampler requested standby before launcher unmount"
        print("POWER left the SP-16 lamps and mute state for the launcher", flush=True)


if __name__ == "__main__":
    main()
