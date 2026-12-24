#!/usr/bin/env python3
"""Whole sessions of the launcher on a PC: autoexec.sh, runner.sh and the host build of the program, with made-up
programs and a stand-in for the unit's own software. Needs root for its own mount namespace (sudo in CI).

    boot/build.sh host out/bootmenu && sudo python3 boot/tests/test_session.py out/bootmenu
"""
import os
import shutil
import subprocess
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import package, program, tree, write, zipped

BOOT = Path(__file__).resolve().parent.parent
STAGE = Path("/tmp/bootmenu")
STICK = Path("/tmp/launcher-test/stick")
UNIT = Path("/root")
SHOW = os.environ.get("SHOW_LOG")
APP = """#!/bin/sh
echo "app output {name}"
env | grep -E '^(BOOTMENU_|HOME=|{name}_|EXTRA)' | sort > "$BOOTMENU_STICK/{name}.env"
echo saved > /root/data/saved-by-{name}
{body}
"""


def sh(command):
    return subprocess.run(["sh", "-c", command], capture_output=True, text=True, check=False).stdout.strip()


class Session(unittest.TestCase):
    def setUp(self):
        for place in (STAGE, STICK):
            place.mkdir(parents=True, exist_ok=True)
        # The name of the device is only a name here. It must exist, or the launcher takes the stick for pulled.
        subprocess.run(["mount", "-t", "tmpfs", "/dev/null", STICK], check=True)
        self.addCleanup(self.end)
        # `exec sleep` would rename the process, and the launcher knows it by its name
        write(UNIT / "pdj/EP085_Main_R", "#!/bin/sh\nls /root/data > /tmp/launcher-test/stock-saw\nwhile :; do sleep 1; done\n")
        (UNIT / "pdj/EP085_Main_R").chmod(0o755)
        (UNIT / "data").mkdir(exist_ok=True)
        write(UNIT / "data/units-own", "do not touch")
        self.image = Path("/tmp/launcher-test/image")
        self.image.mkdir(exist_ok=True)
        for name in ("autoexec.sh", "runner.sh", "ctl.sh"):
            shutil.copy(BOOT / name, self.image)
        self.edit_runner('up=$(cut -d. -f1 /proc/uptime 2>/dev/null)', "up=999")  # this PC may have just started
        shutil.copy(PROGRAM, self.image / "bootmenu")
        self.stock = subprocess.Popen([UNIT / "pdj/EP085_Main_R"])

    def end(self):
        runner = sh(f"cat {STAGE}/runner.pid")
        child = sh(f"cat {STAGE}/child.pid")
        for pid in [runner, child, *self.stocks()]:
            if pid:
                subprocess.run(["kill", "-9", pid], check=False, stderr=subprocess.DEVNULL)
        self.stock.wait()
        time.sleep(1.2)  # the flusher and the watcher see that the session is gone
        text = sh(f"cat {STICK}/data/bootmenu/log.txt")
        for mount in ("/root/data", STAGE / "run", STICK):
            subprocess.run(["umount", "-l", mount], check=False, stderr=subprocess.DEVNULL)
        self.assertEqual((UNIT / "data/units-own").read_text(), "do not touch")
        if SHOW:
            print(text + "\n---- in RAM\n" + self.log())
        subprocess.run(["find", STAGE, "-mindepth", "1", "-delete"], check=True)
        subprocess.run(["find", self.image, "-delete"], check=True)

    @staticmethod
    def stocks():
        return sh("for d in /proc/[0-9]*; do [ \"$(cat $d/comm 2>/dev/null)\" = EP085_Main_R ] && "
                  "! grep -q '^State:.Z' $d/status && echo ${d#/proc/}; done").split()

    def edit_runner(self, old, new):
        text = (self.image / "runner.sh").read_text()
        self.assertIn(old, text)
        (self.image / "runner.sh").write_text(text.replace(old, new))

    def program(self, name, body, ini="", where="apps"):
        write(STICK / where / name / name, APP.format(name=name, body=body))
        write(STICK / where / name / "app.ini", f"args=\n{ini}")
        (STICK / where / name / name).chmod(0o755)

    def start(self, keys=""):
        env = dict(os.environ, BOOTMENU_KEYS=keys)
        subprocess.run(["./autoexec.sh", STICK], cwd=self.image, env=env, check=True)

    def until(self, what, seconds=15):
        end = time.time() + seconds
        while time.time() < end:
            if what():
                return
            time.sleep(0.05)
        self.fail(f"nothing after {seconds} s\n" + sh(f"cat {STAGE}/run.log {STICK}/data/bootmenu/log.txt"))

    def log(self):
        return sh(f"cat {STAGE}/run.log")

    def test_one_program_starts_at_once_with_its_own_data(self):
        self.program("tuner", "while :; do sleep 0.1; done", "env=EXTRA=${STICK}/x\n")
        write(STICK / "tuner.conf", "level=3\r\n# no\nBad=1\n")
        self.start()
        self.until(lambda: (STICK / "tuner.env").exists() and (STICK / "data/tuner/saved-by-tuner").exists())
        self.assertEqual(self.stocks(), [])
        env = dict(line.split("=", 1) for line in (STICK / "tuner.env").read_text().splitlines())
        receipt = env.pop("BOOTMENU_STANDBY_READY")
        self.assertRegex(receipt, r"^/tmp/bootmenu/power\.\w+/ready$")
        self.assertEqual(env, {"BOOTMENU_STICK": str(STICK), "BOOTMENU_APP_ID": "tuner", "BOOTMENU_UNIT": "sp16",
                               "BOOTMENU_APP_DIR": f"{STICK}/apps/tuner", "HOME": f"{STICK}/data/tuner",
                               "BOOTMENU_STANDBY_KEEP_TIMER": "2", "EXTRA": f"{STICK}/x"}
                         | {"BOOTMENU_KEYS": ""})
        self.until(lambda: "app output tuner" in sh(f"cat {STICK}/data/bootmenu/log.txt"))
        # The stick is pulled: the program ends and the unit's own software is back, with the unit's own data
        subprocess.run(["umount", "-l", STICK], check=True)
        self.until(lambda: self.stocks() and not (STAGE / "runner.pid").exists())
        self.assertIn("units-own", sh("cat /tmp/launcher-test/stock-saw; ls /root/data"))
        self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "0")

    def test_a_stick_that_is_in_at_power_on_waits_for_the_units_own_software(self):
        # Its own software is there and has not opened the controls yet
        panel = Path("/tmp/launcher-test/panel")
        write(panel, "")
        self.stock.kill()
        self.stock.wait()
        write(UNIT / "pdj/EP085_Main_R", f"#!/bin/sh\nwhile [ ! -e {panel}.go ]; do sleep 0.1; done\n"
                                         f"exec 7<{panel}\nwhile :; do sleep 1; done\n")
        self.stock = subprocess.Popen([UNIT / "pdj/EP085_Main_R"])
        self.edit_runner("up=999", "up=5")
        self.edit_runner("/dev/subucom_spi0.1", str(panel))
        self.program("tuner", "while :; do sleep 0.1; done")
        self.start()
        time.sleep(3)
        self.assertFalse((STICK / "tuner.env").exists())
        self.assertNotEqual(self.stocks(), [])
        write(f"{panel}.go", "")
        self.until(lambda: (STICK / "tuner.env").exists())
        self.assertIn("for its own software", self.log())
        self.assertEqual(self.stocks(), [])

    def test_a_program_that_ends_at_once_comes_back_to_the_menu_and_then_to_the_unit(self):
        self.program("broken", "exit 9")
        self.start()
        self.until(lambda: self.stocks() and "own software" in self.log(), 30)
        log = self.log()
        self.assertEqual(log.count("broken stopped right away (exit code 9, see data/bootmenu/log.txt)"), 3, log)
        self.assertFalse((STAGE / "mounts").exists())

    def test_the_menu_offers_the_other_program_after_one_ends(self):
        self.program("one", "sleep 0.2")
        self.program("two", "while :; do sleep 0.1; done")
        self.start("p")  # the first menu starts "one", the next one stops at what ran last: go down
        self.until(lambda: (STICK / "one.env").exists())
        self.until(lambda: "one ended with code 0" in self.log())
        subprocess.run([STAGE / "ctl.sh", "run", "two"], check=True, stdout=subprocess.DEVNULL)
        self.until(lambda: (STICK / "two.env").exists())
        self.assertIn("app two", sh(f"{STAGE}/ctl.sh status"))
        subprocess.run([STAGE / "ctl.sh", "official"], check=True, stdout=subprocess.DEVNULL)
        self.until(self.stocks)
        self.assertEqual(sh(f"cat {STAGE}/state"), "idle")

    def test_usb_stop_leaves_no_open_file_on_the_stick(self):
        self.program("sp16app", "touch /tmp/bootmenu/release_log\nwhile :; do sleep 0.1; done")
        self.start()
        self.until(lambda: (STAGE / "log_moved").exists() and (STAGE / "log_moved.watch").exists())
        self.assertEqual(sh("cat /tmp/bootmenu/log.path"), "/tmp/bootmenu/run.log")
        end = sh(f"wc -c < {STICK}/data/bootmenu/log.txt")
        time.sleep(6)
        self.assertEqual(sh(f"wc -c < {STICK}/data/bootmenu/log.txt"), end)
        holders = sh(f"ls -l /proc/[0-9]*/fd 2>/dev/null | grep {STICK}/data/bootmenu/log.txt")
        self.assertEqual(holders, "")

    def test_a_power_off_receipt_that_cannot_be_kept_leaves_the_power_on(self):
        self.program("player", 'if [ ! -e "$BOOTMENU_STICK/asked" ]; then : > "$BOOTMENU_STICK/asked"; '
                               ': > "$BOOTMENU_STANDBY_READY"; exit 76; fi\nwhile :; do sleep 0.1; done')
        self.start()
        self.until(lambda: "standby refused: The boot stick is not there. The power stays on." in self.log())  # /dev/null is no disk
        self.until(lambda: "asked" in tree(STICK) and "app" in sh(f"cat {STAGE}/state"))

    def test_a_power_off_unmounts_the_stick_first(self):
        # A stick on a PC is no block device here, and the panel's program only says what it was asked
        self.edit_runner('-b "$DEV"', '-e "$DEV"')
        self.wrap('[ "$1" != --standby ] || { grep -c " $(cat /tmp/bootmenu/usb.path) " /proc/mounts > /tmp/launcher-test/asked; '
                  'echo "$@" >> /tmp/launcher-test/asked; exit 1; }')
        self.program("player", 'echo keep-timer > "$BOOTMENU_STANDBY_READY"; exit 76')
        self.start()
        self.until(lambda: "returned with the unit still on" in self.log())
        self.assertEqual(sh("cat /tmp/launcher-test/asked"), "0\n--standby --keep-timer")
        self.assertEqual(list(STICK.iterdir()), [])  # not mounted any more

    def test_the_loading_screen_stays_until_the_program_reports_its_picture(self):
        self.wrap('/tmp/bootmenu/bin/real "$@"; rc=$?; [ "$1" != menu ] || '
                  "sed -i \"s/^BM_FRAME_RECEIPT=.*/BM_FRAME_RECEIPT='1'/\" /tmp/bootmenu/choice.sh; exit $rc")
        self.program("player", 'sleep 1.5; pgrep -f "bootmenu/bin/.* load" > "$BOOTMENU_STICK/before"; : > "$BOOTMENU_FRAME_READY"; '
                               'sleep 1; pgrep -f "bootmenu/bin/.* load" > "$BOOTMENU_STICK/after"; while :; do sleep 0.1; done')
        self.start()
        self.until(lambda: (STICK / "after").exists() and "first picture after" in self.log())
        time.sleep(0.2)
        self.assertNotEqual((STICK / "before").read_text(), "")
        self.assertEqual((STICK / "after").read_text(), "")

    def wrap(self, script):
        """Puts `script` in front of the launcher's program."""
        shutil.move(self.image / "bootmenu", self.image / "real")
        write(self.image / "bootmenu", "#!/bin/sh\n" + script + '\nexec /tmp/bootmenu/bin/real "$@"\n')
        with open(self.image / "autoexec.sh", encoding="utf-8") as f:
            text = f.read()
        (self.image / "autoexec.sh").write_text(text.replace('  mkdir -p "$S/bin" "$S/run"\n',
                                                             '  mkdir -p "$S/bin" "$S/run"\n  cp "$IMG/real" "$S/bin/real"\n'))

    def test_a_release_in_updates_is_installed_and_started_with_its_earlier_settings(self):
        write(STICK / "updates/driftos-0.0.8.zip", zipped(package({
            "app/driftos": program(), "app/app.ini": "data=data\nconf=driftos.conf\nprefix=DRIFTOS_\n"})))
        write(STICK / "hdslaveos-sp16-data/hdslaveos-sp16/Settings/old.txt", "mine")
        # The made-up program is one for the SP-16, which a PC cannot run
        self.wrap('/tmp/bootmenu/bin/real "$@"; rc=$?; [ "$1" != menu ] || { cp /tmp/launcher-test/script /tmp/bootmenu/script; chmod 755 /tmp/bootmenu/script; '
                  'sed -i "s#^BM_EXE=.*#BM_EXE=/tmp/bootmenu/script#" /tmp/bootmenu/choice.sh; }; exit $rc')
        write("/tmp/launcher-test/script", APP.format(name="driftos", body="while :; do sleep 0.1; done"))
        self.start()
        self.until(lambda: (STICK / "driftos.env").exists())
        env = (STICK / "driftos.env").read_text()
        self.assertIn(f"BOOTMENU_APP_DIR={STICK}/apps/driftos\n", env)
        self.assertIn(f"HOME={STICK}/data\n", env)
        self.assertIn("BOOTMENU_STORAGE_ID=hdslaveos-sp16\n", env)
        self.assertTrue((STICK / "data/hdslaveos-sp16/Settings/old.txt").exists())
        self.assertFalse((STICK / "updates/driftos-0.0.8.zip").exists() or (STICK / "hdslaveos-sp16-data").exists())


if __name__ == "__main__":
    if os.environ.get("LAUNCHER_TEST_INSIDE") != "1":
        program = Path(sys.argv[1]).resolve()
        os.execvpe("unshare", ["unshare", "-m", "--propagation", "private", sys.executable, __file__, str(program), *sys.argv[2:]],
                   dict(os.environ, LAUNCHER_TEST_INSIDE="1"))
    PROGRAM = Path(sys.argv.pop(1))
    for hidden in ("/root", "/tmp/bootmenu", "/tmp/launcher-test"):
        Path(hidden).mkdir(exist_ok=True)
        subprocess.run(["mount", "-t", "tmpfs", "tmpfs", hidden], check=True)
    busybox = shutil.which("busybox")
    if busybox:  # the unit's shell
        subprocess.run(["mount", "--bind", busybox, os.path.realpath("/bin/sh")], check=True)
    unittest.main()
