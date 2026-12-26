#!/usr/bin/env python3
"""Whole sessions of the launcher on a PC: autoexec.sh, runner.sh and the host build of the program, on a stick that is a
FAT32 image, with made-up programs and stand-ins for the unit's own software and its panel. Each test has processes,
mounts and a /dev of its own, so they run side by side. Needs root (sudo in CI), busybox and mkfs.vfat.

    boot/build.sh host out/bootmenu && sudo python3 boot/tests/test_session.py out/bootmenu [NAME...]
"""
import concurrent.futures
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from hashlib import sha256
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stick import package, program, tree, write, zipped

BOOT = Path(__file__).resolve().parent.parent
STAGE = Path("/dev/bootmenu")
STICK = Path("/media/usb1/sda1")
TEST = Path("/run/launcher-test")
UNIT = Path("/root")
STOCK = UNIT / "pdj/EP085_Main_R"
LOG = STICK / "data/bootmenu/log.txt"
PANEL_DEVICE = Path("/dev/subucom_spi0.1")
SOUND = Path("/dev/snd/pcmC0D0p")
LOOP = "while :; do sleep 0.1; done"
APP = """#!/bin/sh
echo "app output {name}"
env | grep -E '^(BOOTMENU_|HOME=|{name}_|EXTRA)' | grep -v BOOTMENU_KEYS | sort > "$BOOTMENU_STICK/{name}.now" && mv "$BOOTMENU_STICK/{name}.now" "$BOOTMENU_STICK/{name}.env"
echo saved > /root/data/saved-by-{name}
{body}
"""
# In front of the launcher's program: a panel that answers with what the test says, and notes what it was asked for
PANEL = """#!/bin/sh
T=/run/launcher-test
case "$1" in
  --power)
    sleep "$(cat $T/power-takes 2>/dev/null || echo 0)"
    [ ! -e $T/sys-root/panel ] || echo "$*" >> $T/two-at-the-panel
    exit "$(cat $T/power 2>/dev/null || echo 1)" ;;
  --standby)
    if grep -q " /media/usb1/sda1 " /proc/mounts; then on=mounted; else on=unmounted; fi
    echo "$on $*" >> $T/asked
    cut -d' ' -f1 /proc/uptime >> $T/asked-at
    sleep "$(cat $T/standby-takes 2>/dev/null || echo 0)"
    exit "$(cat $T/standby 2>/dev/null || echo 1)" ;;
  menu)
    echo "$*" >> $T/menus
    [ "$(wc -l < $T/menus)" = 1 ] || export BOOTMENU_KEYS="$(cat $T/keys 2>/dev/null || echo w)" # one that comes back waits
    while [ -f $T/menu-waits ]; do sleep 0.1; done
    if [ -f $T/menu-power ]; then rm $T/menu-power; exit 76; fi ;;
esac
"""


def sh(command):
    return subprocess.run(["sh", "-c", command], capture_output=True, text=True, check=False).stdout.strip()


def run(*command):
    subprocess.run([str(c) for c in command], check=True)


def text(path):
    return Path(path).read_text(errors="replace") if Path(path).exists() else ""


class Session(unittest.TestCase):
    def setUp(self):
        self.stock = None
        self.busybox = TEST / "bin"
        self.busybox.mkdir()
        for name in sh("busybox --list").split():
            (self.busybox / name).symlink_to(shutil.which("busybox"))
        STICK.mkdir(parents=True, exist_ok=True)
        self.plug_in()
        (UNIT / "data").mkdir()
        write(UNIT / "data/units-own", "do not touch")
        # It has its panel and its sound open while it runs. (`exec sleep` would rename it: the launcher knows its name.)
        write(PANEL_DEVICE, "")
        write(SOUND, "")
        self.write_stock(f"exec 7<{PANEL_DEVICE} 8<{SOUND}\nls /root/data > {TEST}/stock-saw\n{LOOP}\n")
        self.image = TEST / "image"
        self.image.mkdir()
        for name in ("autoexec.sh", "runner.sh", "ctl.sh"):
            shutil.copy(BOOT / name, self.image)
        write(self.image / "real", PROGRAM)
        self.wrap("")
        self.stock = subprocess.Popen([STOCK])
        self.addCleanup(self.end)

    def end(self):
        sh(f"kill -9 $(cat {STAGE}/runner.pid {STAGE}/watcher.pid)")
        while sh("grep -c ' /root/data ' /proc/mounts") != "0":  # of a program that still runs
            run("umount", "-l", "/root/data")
        self.assertEqual(text(UNIT / "data/units-own"), "do not touch")
        if os.environ.get("SHOW_LOG"):
            print(self.log())

    # ---- the unit and its stick ----
    def plug_in(self):
        """The device exists while the stick is in, as on the unit."""
        run("mknod", LOOP_DEVICE, "b", "7", LOOP_DEVICE.removeprefix("/dev/loop"))
        run("mount", "-t", "vfat", "-o", "rw,noatime,fmask=0000,dmask=0000,codepage=437,iocharset=iso8859-1,utf8", LOOP_DEVICE, STICK)

    def pull(self):
        run("umount", "-l", STICK)
        os.unlink(LOOP_DEVICE)

    def write_stock(self, body):
        write(STOCK, "#!/bin/sh\n" + body)
        STOCK.chmod(0o755)

    def kill_stock(self):
        self.stock.kill()
        self.stock.wait()

    @staticmethod
    def stocks():
        return sh("for d in /proc/[0-9]*; do [ \"$(cat $d/comm 2>/dev/null)\" = EP085_Main_R ] && "
                  "! grep -q '^State:.Z' $d/status && echo ${d#/proc/}; done").split()

    # ---- the launcher ----
    def wrap(self, script):
        write(self.image / "bootmenu", PANEL + script + f'\nexec {TEST}/image/real "$@"\n')
        for name in ("bootmenu", "real"):
            (self.image / name).chmod(0o755)

    def edit_runner(self, old, new):
        script = (self.image / "runner.sh").read_text()
        self.assertIn(old, script)
        (self.image / "runner.sh").write_text(script.replace(old, new))

    def stand_in(self, file, name, body):
        """A command for this script only. A function: some BusyBox shells look at their own commands before PATH."""
        script = (self.image / file).read_text()
        self.assertTrue(script.startswith("#!/bin/sh\n"))
        (self.image / file).write_text(script.replace("\n", f'\n{name}() {{ {body}; command {name} "$@"; }}\n', 1))

    def program(self, name, body=LOOP, ini="", where="apps"):
        write(STICK / where / name / name, APP.format(name=name, body=body))
        write(STICK / where / name / "app.ini", f"exe={name}.sh\n{ini}")
        (STICK / where / name / name).rename(STICK / where / name / f"{name}.sh")

    def start(self, keys="w", **env):
        env = dict(os.environ, BOOTMENU_KEYS=keys, PATH=f"{self.busybox}:{os.environ['PATH']}", **env)
        subprocess.run(["./autoexec.sh", STICK], cwd=self.image, env=env, check=True)

    def until(self, what, seconds=20):
        end = time.time() + seconds
        while time.time() < end:
            if what():
                return
            time.sleep(0.05)
        self.fail(f"nothing after {seconds} s\n" + self.log())

    def until_log(self, words, seconds=20):
        self.until(lambda: words in self.log(), seconds)

    def log(self):
        return "\n".join(f"---- {p}\n{text(p)}" for p in (LOG, STAGE / "run.log", TEST / "asked", TEST / "menus"))

    def ended(self):
        return not (STAGE / "runner.pid").exists()

    def asked(self):
        return text(TEST / "asked").splitlines()

    # ---- a start ----
    def test_a_program_starts_with_its_own_data_and_the_unit_gets_its_own_back(self):
        self.program("tuner", ini="env=EXTRA=${STICK}/x\n")
        write(STICK / "tuner.conf", "level=3\r\n# no\nBad=1\n")
        write(STICK / "bootmenu.conf", "timeout=1\n")
        self.start()  # nobody touches anything
        self.until(lambda: (STICK / "tuner.env").exists() and (STICK / "data/tuner/saved-by-tuner").exists())
        self.assertEqual(self.stocks(), [])
        env = dict(line.split("=", 1) for line in text(STICK / "tuner.env").splitlines())
        self.assertRegex(env.pop("BOOTMENU_STANDBY_READY"), r"^/dev/bootmenu/power\.\w+/ready$")
        self.assertEqual(env, {"BOOTMENU_STICK": str(STICK), "BOOTMENU_APP_ID": "tuner", "BOOTMENU_UNIT": "sp16",
                               "BOOTMENU_APP_DIR": f"{STICK}/apps/tuner", "HOME": f"{STICK}/data/tuner",
                               "BOOTMENU_STANDBY_KEEP_TIMER": "2", "EXTRA": f"{STICK}/x"})
        self.assertEqual(os.readlink("/tmp/bootmenu"), str(STAGE))  # where programs look
        self.until(lambda: "app output tuner" in text(LOG))
        self.pull()
        self.until(lambda: self.stocks() and self.ended())
        self.assertEqual(len(self.stocks()), 1)
        self.assertIn("units-own", sh(f"cat {TEST}/stock-saw; ls /root/data"))
        self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "0")

    def test_driftos_and_ember16_share_a_stick(self):
        self.program("driftos", "sleep 0.3", "data=data\n")
        self.program("sp16app", "sleep 0.3")
        write(STICK / "PIONEER DJ SAMPLER/Projects/a.prj", "mine")
        self.start("p")  # each menu starts the one that it opens at
        self.until_log("driftos ended with code 0")
        run(STAGE / "ctl.sh", "run", "sp16app")
        self.until_log("sp16app ended with code 0")
        files = tree(STICK)
        self.assertIn("data/saved-by-driftos", files)  # DriftOS makes data/driftos itself
        self.assertIn("data/sp16app/saved-by-sp16app", files)
        self.assertNotIn("sp16app-data/saved-by-sp16app", files)
        # A stick that EMBER16's own menu has used: its settings are found
        write(STICK / "sp16app-data/sp16app_resume", "x")
        run(STAGE / "ctl.sh", "run", "sp16app")
        self.until(lambda: (STICK / "sp16app-data/saved-by-sp16app").exists())
        self.assertEqual(files["PIONEER DJ SAMPLER/Projects/a.prj"], b"mine")

    def test_the_stick_is_in_at_power_on(self):
        self.kill_stock()
        # The unit has not put its /tmp in place yet, and its own software comes later
        run("umount", "/tmp")
        def first_tmp():
            return sorted(p for p in Path("/tmp").rglob("*") if "launcher-stick-" not in str(p))  # of the other tests
        before = first_tmp()
        write(STICK / "bootmenu.conf", "timeout=0\npower_on_timeout=1\n")
        self.program("tuner")
        # A start menu inside the unit comes up soon after the panel is open, unless it finds a session at its own place
        self.write_stock(f"while [ ! -e {TEST}/go ]; do sleep 0.1; done\nexec 7<{PANEL_DEVICE}\n"
                         f"cat /tmp/bootmenu/runner.pid > {TEST}/session-found\nsleep 1\nexec 8<{SOUND}\n{LOOP}\n")
        write(UNIT / "pdj/apl_start", f"#!/bin/sh\nsleep 2\nexec {STOCK}\n")
        self.stock = subprocess.Popen(["sh", UNIT / "pdj/apl_start"])
        self.start()
        self.assertEqual(first_tmp(), before)
        run("mount", "-t", "tmpfs", "tmpfs", "/tmp")
        time.sleep(4)
        self.assertEqual(text(TEST / "menus"), "")
        self.assertEqual(len(self.stocks()), 1)
        write(TEST / "go", "")
        self.until(lambda: (STICK / "tuner.env").exists())
        self.assertIn("--start power-on", text(TEST / "menus"))
        self.assertIn("the menu takes over", self.log())
        self.assertEqual(text(TEST / "session-found"), text(STAGE / "runner.pid"))
        self.assertEqual(self.stocks(), [])
        self.assertEqual(os.readlink("/tmp/bootmenu"), str(STAGE))
        self.pull()
        self.until(self.ended)
        self.assertFalse(os.path.lexists("/tmp/bootmenu"))  # the next stick can have another launcher, with a folder there

    def test_the_stick_is_pulled_during_power_on(self):
        self.kill_stock()
        write(UNIT / "pdj/apl_start", f"#!/bin/sh\nsleep 5\nexec {STOCK}\n")
        own = subprocess.Popen(["sh", UNIT / "pdj/apl_start"])
        self.start()
        time.sleep(1)
        self.pull()
        self.until(self.ended)
        time.sleep(1)
        self.assertEqual(self.stocks(), [str(own.pid)])  # the unit's own start of it, and no second one

    def test_the_stick_is_pulled_before_the_launcher_has_looked_for_the_units_software(self):
        self.kill_stock()
        write(UNIT / "pdj/apl_start", f"#!/bin/sh\nsleep 6\nexec {STOCK}\n")
        own = subprocess.Popen(["sh", UNIT / "pdj/apl_start"])
        self.edit_runner("stock_pids() { # the running ones; a zombie does not count", "stock_pids() { sleep 1")
        self.start()
        time.sleep(0.5)
        self.pull()
        self.until(self.ended, 40)
        time.sleep(2)
        self.assertEqual(self.stocks(), [str(own.pid)])

    def test_nothing_of_a_program_runs_on_beside_the_units_software(self):
        """Neither when the stick is pulled nor when the unit's own software is asked for."""
        for leave in (self.pull, lambda: run(STAGE / "ctl.sh", "official")):
            self.program("player", f"sh -c 'while :; do date > /root/data/late; sleep 0.1; done # helper'\n")
            write(STICK / "bootmenu.next", "player\n")
            self.start()
            self.until(lambda: (UNIT / "data/late").exists())
            leave()
            self.until(self.stocks)
            self.assertEqual(sh("pgrep -f '[#] helper'"), "")
            time.sleep(0.5)
            self.assertEqual(sorted(os.listdir(UNIT / "data")), ["units-own"])
            self.assertEqual(len(self.stocks()), 1)
            if leave == self.pull:
                self.until(self.ended)
                self.plug_in()

    def test_a_helper_does_not_write_into_the_units_own_data(self):
        """The program has ended, and its folder is taken off /root/data: for the menu, or to switch off."""
        self.start()
        self.until(lambda: text(TEST / "menus"))
        for i, end in enumerate(("exit 0", ': > "$BOOTMENU_STANDBY_READY"; exit 76')):  # this panel never switches off
            with self.subTest(end):
                self.program("player", f"sh -c 'while :; do date > /root/data/late; sleep 0.1; done # helper' &\nsleep 1; {end}")
                run(STAGE / "ctl.sh", "run", "player")
                self.until(lambda n=i + 1: text(TEST / "menus").count("--start again") == n, 40)
                time.sleep(0.5)
                self.assertEqual(sh("pgrep -f '[#] helper'"), "")
                self.assertEqual(os.listdir(UNIT / "data"), ["units-own"])

    def restart_stock(self, body):
        Path("/mnt/emmc").mkdir(exist_ok=True)
        sh(f"kill -9 {' '.join(self.stocks())}")
        self.write_stock(f"exec 7<{PANEL_DEVICE} 8<{SOUND}\n{body}\n{LOOP}\n")
        self.stock = subprocess.Popen([STOCK])

    SAVE = "\n".join(f"exec 9> /mnt/emmc/{name}; for i in 1 2 3 4 5 6 7 8; do echo $i >&9; sleep 0.2; done; exec 9>&-; sleep 0.1"
                     for name in ("song", "song.settings"))

    def saved(self):
        self.assertEqual([text(f"/mnt/emmc/{name}").split() for name in ("song", "song.settings")], [list("12345678")] * 2)

    def test_the_units_software_finishes_a_save_before_it_is_stopped(self):
        self.restart_stock(f"while [ ! -e {TEST}/menus ]; do sleep 0.05; done\n{self.SAVE}")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        self.until(lambda: not self.stocks())
        self.saved()

    def test_a_file_that_the_units_software_keeps_open(self):
        """Then it is stopped after a few seconds, and after ten when it never comes to an end."""
        for body, least, most in (("exec 9> /mnt/emmc/history", 2.5, 8),
                                  ("exec 9> /mnt/emmc/take\nwhile :; do echo x >&9; sleep 0.1; done", 9, 16)):
            with self.subTest(body):
                (TEST / "menus").unlink(missing_ok=True)
                self.restart_stock(body)
                self.start()
                self.until(lambda: text(TEST / "menus"))
                begun = time.time()
                self.until(lambda: not self.stocks(), 25)
                self.assertGreater(time.time() - begun, least)
                self.assertLess(time.time() - begun, most)
                self.pull()
                self.until(self.ended)
                self.plug_in()

    def test_the_units_software_as_a_program_finishes_a_save(self):
        write(STICK / "apps/own/app.ini", "exe=official\nname=Own\n")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        Path("/mnt/emmc").mkdir(exist_ok=True)
        self.write_stock(f"exec 7<{PANEL_DEVICE} 8<{SOUND}\n{self.SAVE}\n{LOOP}\n")
        run(STAGE / "ctl.sh", "run", "own")
        self.until(lambda: text("/mnt/emmc/song"))
        run(STAGE / "ctl.sh", "menu")
        self.assertEqual(self.stocks(), [])
        self.saved()

    def test_two_that_start_the_units_software_at_once(self):
        """The watcher and the session, when the unit takes a while to start it."""
        self.edit_runner('exec setsid "$STOCK"', 'sleep 3; exec setsid "$STOCK"')
        self.edit_runner("restore_stock # first: the unit is usable again at once", "sleep 2; restore_stock")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        self.until(lambda: not self.stocks())
        self.pull()
        self.until(lambda: self.stocks() and self.ended())
        time.sleep(4)
        self.assertEqual(len(self.stocks()), 1)

    def test_a_program_without_a_folder_has_one_in_ram(self):
        self.program("tool", ini="data=none\n")
        self.start("p")
        self.until(lambda: (STICK / "tool.env").exists() and "saved" in text(UNIT / "data/saved-by-tool"))
        self.assertEqual(os.listdir(UNIT / "data"), ["saved-by-tool"])
        self.assertIn("HOME=/root/data\n", text(STICK / "tool.env"))
        self.assertNotIn("WARNING", self.log())
        self.assertFalse((STICK / "data/tool").exists())
        self.pull()
        self.until(lambda: self.stocks() and self.ended())
        self.assertEqual(os.listdir(UNIT / "data"), ["units-own"])

    def test_a_stick_that_takes_no_log_still_has_a_menu(self):
        """It is write-protected, or full."""
        self.program("tuner")
        for full in (True, False):
            with self.subTest(full=full):
                (TEST / "menus").unlink(missing_ok=True)
                if full:
                    sh(f"dd if=/dev/zero of={STICK}/fill bs=64k; dd if=/dev/zero of={STICK}/fill2 bs=512")
                else:
                    (STICK / "fill").unlink()
                    run("mount", "-o", "remount,ro", STICK)
                self.start()
                self.until(lambda: "--message This stick is full or write-protected: nothing can be saved on it." in text(TEST / "menus"))
                self.assertFalse(LOG.exists())
                with open(STAGE / "run.log", "a", encoding="ascii") as log:
                    log.write("x" * 1_200_000)
                self.until(lambda: (STAGE / "run.log").stat().st_size < 100_000)  # it does not fill the RAM
                self.pull()
                self.until(lambda: self.stocks() and self.ended())
                self.plug_in()

    def test_a_stick_with_two_partitions(self):
        """The unit mounts both on the same folder, and may start the launcher twice."""
        self.program("tuner")
        run("umount", STICK)
        os.unlink(LOOP_DEVICE)
        run("mount", "-t", "tmpfs", "tmpfs", STICK)
        first = TEST / "first"
        first.mkdir()
        run("mount", "--bind", STICK, first)
        self.plug_in()
        write(TEST / "menu-power", "")
        write(TEST / "menu-waits", "")  # until both have started
        write(TEST / "standby", "2")  # on again before the panel cut the power
        env = dict(os.environ, BOOTMENU_KEYS="w", PATH=f"{self.busybox}:{os.environ['PATH']}")
        self.stand_in("autoexec.sh", "cp", "sleep 0.5")  # a slow stick, so that the two are at it together
        both = [subprocess.Popen(["./autoexec.sh", STICK], cwd=self.image, env=env) for _ in range(2)]
        self.assertEqual([one.wait() for one in both], [0, 0])
        (TEST / "menu-waits").unlink()
        self.until(lambda: text(TEST / "menus").count("--start again"))
        self.assertEqual(self.asked(), ["mounted --standby --check-power"])  # the other partition: nothing was written there
        self.assertTrue((STICK / "apps/tuner").exists())
        self.assertEqual(len(text(TEST / "menus").splitlines()), 2)
        self.assertEqual(sh("ps -o args | grep -c '[r]unner.sh'"), "3")  # the session, its logger and its watcher
        # The second one found the first one's session, not files that were half there
        self.assertEqual(self.log().count("==== DriftOS"), 2)
        self.assertIn("is still ending, waiting for it", self.log())
        self.assertFalse(Path(f"{STAGE}.lock").exists())
        self.assertEqual(os.listdir(first), [])

    def test_a_stick_behind_a_hub(self):
        run("umount", STICK)
        os.unlink(LOOP_DEVICE)
        hub = Path("/media/sda1")
        hub.mkdir()
        run("mknod", LOOP_DEVICE, "b", "7", LOOP_DEVICE.removeprefix("/dev/loop"))
        run("mount", "-t", "vfat", "-o", "rw,noatime,fmask=0000,dmask=0000", LOOP_DEVICE, hub)
        env = dict(os.environ, BOOTMENU_KEYS="w", PATH=f"{self.busybox}:{os.environ['PATH']}")
        subprocess.run(["./autoexec.sh", "/media//sda1"], cwd=self.image, env=env, check=True)
        self.until(lambda: "--stick /media/sda1 " in text(TEST / "menus"))
        run("umount", "-l", hub)
        os.unlink(LOOP_DEVICE)
        self.until(lambda: self.stocks() and self.ended())

    def test_the_stick_is_put_back_while_the_session_still_ends(self):
        self.start()
        self.until(lambda: text(TEST / "menus"))
        self.edit_runner("restore_stock # first: the unit is usable again at once", "sleep 4; restore_stock")
        self.pull()
        self.until(self.ended)
        self.plug_in()
        self.start()
        self.until(lambda: text(TEST / "menus").count("--stick") == 2)
        self.pull()
        self.until(lambda: (STAGE / "gone").exists())
        self.assertFalse(self.ended())
        self.plug_in()
        self.start()  # waits for the other one
        self.assertIn("is still ending, waiting for it", text(LOG))
        self.assertIn("the end of the last session", text(LOG))
        self.until(lambda: text(TEST / "menus").count("--stick") == 3)

    def test_what_a_killed_session_left_is_undone(self):
        self.program("tuner")
        self.start("p")
        self.until(lambda: (STICK / "tuner.env").exists())
        for name in ("runner.pid", "watcher.pid", "child.pid"):
            sh(f"kill -9 $(cat {STAGE}/{name})")
        time.sleep(1.2)
        (STAGE / "power.old").mkdir()
        write(STAGE / "power.old/ready", "")
        self.start()
        self.assertIn("autoexec: undid /root/data", text(LOG))
        self.assertEqual(text(UNIT / "data/units-own"), "do not touch")
        self.assertFalse((STAGE / "power.old").exists())

    def test_a_program_that_ends_at_once(self):
        self.program("broken", "exit 9")
        write(TEST / "keys", "p")
        self.start("p")  # started by hand, three times
        self.until(lambda: self.stocks() and "own software" in self.log(), 30)
        self.assertIn("broken stopped right away (exit code 9, see data/bootmenu/log.txt)", self.log())
        menus = text(TEST / "menus").splitlines()
        self.assertEqual(len(menus), 3)
        self.assertIn("--start plugged-in", menus[0])
        for later in menus[1:]:
            self.assertRegex(later, "--start again .*--message broken stopped right away")
        self.assertFalse((STAGE / "mounts").exists())

    LATE = 'echo "$1" > "$STAGE/child.pid"'

    def test_the_stick_is_pulled_as_a_program_starts(self):
        self.edit_runner(self.LATE, "sleep 4; " + self.LATE)
        self.program("tuner", "trap '' TERM; " + LOOP)
        write(STICK / "bootmenu.next", "tuner\n")  # without the menu
        self.start()
        self.until(lambda: (STICK / "tuner.env").exists())
        self.pull()
        self.until(self.ended)
        self.assertEqual(len(self.stocks()), 1)
        self.assertEqual(sh("pgrep -f [t]uner.sh"), "")

    def test_the_stick_is_pulled_before_a_program_gets_its_folder(self):
        """The unit's own software is started then, and nothing may come over its data."""
        # The session goes on only once that software runs, and leaves what it did there for a moment.
        self.edit_runner("  bind_data || return\n",
                         f"  touch {TEST}/late; while [ ! -f {TEST}/started ]; do nap; done; touch {TEST}/reached\n"
                         "  bind_data || return\n  sleep 1\n")
        self.program("tuner")
        write(STICK / "bootmenu.next", "tuner\n")  # without the menu
        self.start()
        self.until(lambda: (TEST / "late").exists())
        # Each look on a line of its own: an empty folder over its data counts too.
        self.write_stock(f"while :; do echo \"[$(ls /root/data)]\" >> {TEST}/stock-saw; sleep 0.05; done\n")
        (TEST / "stock-saw").unlink(missing_ok=True)
        self.pull()
        self.until(lambda: text(TEST / "stock-saw"))
        write(TEST / "started", "")
        self.until(lambda: (TEST / "reached").exists() and self.ended())
        self.assertEqual(set(text(TEST / "stock-saw").splitlines()), {"[units-own]"})
        self.assertEqual(len(self.stocks()), 1)

    def test_no_room_to_note_a_programs_folder(self):
        """Nothing would take the folder away again."""
        self.program("tuner")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        (STAGE / "mounts").mkdir()  # cannot be written, like a full /dev
        run(STAGE / "ctl.sh", "run", "tuner")
        self.until(lambda: "tuner cannot start: there is no room in RAM" in text(TEST / "menus"))
        self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "0")
        self.assertFalse((STICK / "tuner.env").exists())
        (STAGE / "mounts").rmdir()

    def test_the_units_software_does_not_stop(self):
        """No second one, and no program, beside it."""
        write(STICK / "apps/own/app.ini", "exe=official\nname=Own\n")
        self.program("tuner")
        self.wrap('[ "$1" != stop-stock ] || exit 1')
        self.start()
        self.until(lambda: text(TEST / "menus"))
        self.until(lambda: not self.stocks())
        self.write_stock(f"echo started >> {TEST}/starts\n{LOOP}\n")
        for name in ("own", "tuner"):
            with self.subTest(name):
                self.kill_stock()
                (TEST / "starts").unlink(missing_ok=True)
                self.stock = subprocess.Popen([STOCK])
                self.until(lambda: text(TEST / "starts"))
                run(STAGE / "ctl.sh", "run", name)
                says = f"{'Own' if name == 'own' else name} cannot start: the unit's own software does not stop"
                self.until(lambda says=says: says in text(TEST / "menus"))
                self.assertEqual(text(TEST / "starts"), "started\n")
                self.assertFalse((STICK / "tuner.env").exists())
                self.until(lambda: not self.stocks())  # the menu's own way

    def test_only_the_menu_writes_the_stick_while_it_renames_an_update(self):
        self.stand_in("runner.sh", "sync", f"echo x >> {TEST}/syncs")
        plan = STICK / "data/bootmenu/update/plan.txt"

        def syncs(seconds):
            write(plan, "an update that is not finished\n")
            time.sleep(1)
            before = len(text(TEST / "syncs"))
            time.sleep(seconds)
            self.assertTrue(plan.exists())
            return len(text(TEST / "syncs")) - before
        self.start()
        self.until(lambda: text(TEST / "syncs"))
        self.assertEqual(syncs(11), 0)
        self.assertEqual(text(STAGE / "state"), "menu\n")
        self.program("tuner")
        run(STAGE / "ctl.sh", "run", "tuner")
        self.until(lambda: (STICK / "tuner.env").exists())
        self.assertGreater(syncs(7), 0)  # what a program saves is written out, whatever became of the update

    def test_another_program_after_one_ends(self):
        self.edit_runner(self.LATE, "sleep 1; " + self.LATE)  # so that the next request comes before it
        self.program("one", "sleep 0.2")
        self.program("two")
        self.start("p")
        self.until_log("one ended with code 0")
        run(STAGE / "ctl.sh", "run", "two")
        self.until(lambda: (STICK / "two.env").exists())
        self.assertIn("app two", sh(f"{STAGE}/ctl.sh status"))
        run(STAGE / "ctl.sh", "official")
        self.until(self.stocks)
        self.until(lambda: text(STAGE / "state").strip() == "idle")

    def test_an_update_that_was_cut_off_comes_before_a_program_that_is_asked_for(self):
        self.program("one")
        self.program("two")
        write(TEST / "keys", "p")  # for the menu that comes back
        self.start("p")
        self.until(lambda: (STICK / "one.env").exists())
        steps = "say\tx\nold\tapps/two\tdata/bootmenu/replaced/apps/two\nnew\tdata/bootmenu/update/files/app\tapps/two\n"
        plan = STICK / "data/bootmenu/update/plan.txt"
        write(plan, f"{steps}end\t{sha256(steps.encode()).hexdigest()}\n---\n")
        (STICK / "one.env").unlink()
        run(STAGE / "ctl.sh", "run", "two")
        self.until(lambda: (STICK / "one.env").exists())  # from the menu, which has the update behind it
        self.assertIn("two has to wait: an update is not finished", self.log())
        self.assertFalse(plan.exists())
        self.assertTrue((STICK / "apps/two/two.sh").exists())
        self.assertFalse((STICK / "two.env").exists())

    def test_what_a_program_asks_for_the_next_start(self):
        self.program("one")
        self.program("two")
        for asked, runs in (("two\r\n", "two"), ("../../bin/sh", ""), ("nothing-like-it", ""), ("menu", "")):
            with self.subTest(asked):
                write(STICK / "bootmenu.next", asked)
                write(STICK / "bootmenu.stay", "")
                write(STICK / "bootmenu.version", "5\n")  # of another start menu that this stick had
                (TEST / "menus").unlink(missing_ok=True)
                (STICK / "two.env").unlink(missing_ok=True)
                self.start()
                self.until(lambda r=runs: (STICK / "two.env").exists() if r else "--start again" in text(TEST / "menus"))
                for name in ("next", "stay", "version"):
                    self.assertFalse((STICK / f"bootmenu.{name}").exists(), name)
                self.pull()
                self.until(self.ended)
                self.plug_in()

    def test_what_is_inside_the_unit_stays_as_it_is(self):
        self.start()
        self.until(lambda: text(TEST / "menus"))
        own = Path("/mnt/emmc/sp16boot")
        write(own / "bootmenu.version", "5\n")
        subprocess.run(["./autoexec.sh", own], cwd=self.image, check=True)
        self.assertEqual(text(own / "bootmenu.version"), "5\n")

    def leave_image_mounted(self):
        """The unit mounts autoexec.bin to run it. Sometimes it stays, on a loop device that has the file open for writing."""
        write(STICK / "autoexec.bin", bytes(2 << 20))
        subprocess.run(["mkfs.vfat", STICK / "autoexec.bin", "1024"], check=True, stdout=subprocess.DEVNULL)
        run("mknod", "/dev/loop-control", "c", 10, 237)
        for i in range(128):
            if not Path(f"/dev/loop{i}").exists():
                run("mknod", f"/dev/loop{i}", "b", 7, i)
        size = (1 << 20) + 512 * random.randrange(1, 2048)  # the tests beside this one take devices, too: this says which is ours
        device = subprocess.run(["losetup", "-f", "--show", "--sizelimit", str(size), STICK / "autoexec.bin"], check=True,
                                capture_output=True, text=True).stdout.strip()
        limit = f"/sys/block/{device.removeprefix('/dev/')}/loop/sizelimit"
        self.addCleanup(sh, f"umount -l /mnt/iso; [ \"$(cat {limit})\" != {size} ] || losetup -d {device}")
        Path("/mnt/iso").mkdir()
        run("mount", "-t", "vfat", device, "/mnt/iso")
        return lambda: text(limit).strip() == str(size)  # is it still set up?

    def test_the_image_that_the_unit_left_mounted(self):
        self.leave_image_mounted()
        write(TEST / "menu-power", "")
        self.start()
        self.until(self.asked, 30)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertIn("a start menu's image was still mounted", self.log())

    def test_a_device_that_is_not_let_go_at_once(self):
        """The unit's Linux refuses while anything else has it open, and the stick could then not be closed."""
        set_up = self.leave_image_mounted()
        umount = shutil.which("umount")  # this one leaves the device to losetup
        self.stand_in("runner.sh", "umount", f'[ "$1" != /mnt/iso ] || {{ {umount} /mnt/iso; return; }}')
        self.stand_in("runner.sh", "losetup", f'echo x >> {TEST}/tries; [ "$(wc -l < {TEST}/tries)" -gt 2 ] || return 1')
        write(TEST / "menu-power", "")
        self.start()
        self.until(self.asked, 30)
        self.assertEqual(len(text(TEST / "tries").split()), 3)
        self.assertFalse(set_up())
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")

    def test_two_images_that_the_unit_left_mounted(self):
        self.leave_image_mounted()
        run("mount", "-t", "tmpfs", "tmpfs", "/mnt/iso")  # of a start menu inside the unit
        write(TEST / "menu-power", "")
        self.start()
        self.until(self.asked, 30)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertEqual(sh("grep -c ' /mnt/iso ' /proc/mounts"), "0")

    def test_usb_stop_leaves_no_open_file_on_the_stick(self):
        self.program("sp16app", f"touch /tmp/bootmenu/release_log\n{LOOP}")
        self.start("p")
        self.until(lambda: (STAGE / "log_moved").exists() and (STAGE / "log_moved.watch").exists())
        self.assertEqual(text("/tmp/bootmenu/log.path"), f"{STAGE}/run.log\n")
        end = len(text(LOG))
        time.sleep(6)
        self.assertEqual(len(text(LOG)), end)
        self.assertEqual(sh(f"ls -l /proc/[0-9]*/fd 2>/dev/null | grep {LOG}"), "")

    def test_a_stick_that_was_closed_to_be_pulled_opens_for_the_next_program(self):
        """It is no error on the stick, also when the program closed it through its own folder."""
        for place in ("/root/data", str(STICK)):
            self.program("sp16app", f"[ ! -e /tmp/closed-once ] || {{ echo saved > \"$BOOTMENU_STICK/again\"; {LOOP}; }}\n"
                                    "touch /tmp/closed-once /tmp/bootmenu/release_log\nuntil [ -e /tmp/bootmenu/log_moved ]; do sleep 0.1; done\n"
                                    f"mount -o remount,ro {place}")
            try:
                write(TEST / "keys", "p")  # for the menu that comes back
                (TEST / "menus").unlink(missing_ok=True)
                self.start("p")
                self.until(lambda: (STICK / "again").exists())
                self.assertEqual(text(STICK / "again"), "saved\n")
                self.assertNotIn("error on the stick", self.log())
                self.assertIn("the stick was read-only: it is open for writing again", self.log())
            finally:
                Path("/tmp/closed-once").unlink(missing_ok=True)
            self.pull()
            self.until(self.ended)
            (STICK / "again").unlink(missing_ok=True)
            self.plug_in()

    def test_the_loading_screen_stays_until_the_program_reports_its_picture(self):
        self.wrap(f'if [ "$1" = menu ]; then {TEST}/image/real "$@"; rc=$?; '
                  f"sed -i \"s/^BM_FRAME_RECEIPT=.*/BM_FRAME_RECEIPT='1'/\" {STAGE}/choice.sh; exit $rc; fi")
        self.program("player", 'sleep 1.5; pgrep -f "real load" > "$BOOTMENU_STICK/before"; : > "$BOOTMENU_FRAME_READY"; '
                               f'sleep 1; pgrep -f "real load" > "$BOOTMENU_STICK/after"; {LOOP}')
        self.start("p")
        self.until(lambda: (STICK / "after").exists() and "first picture after" in self.log())
        time.sleep(0.2)
        self.assertNotEqual(text(STICK / "before"), "")
        self.assertEqual(text(STICK / "after"), "")

    def test_a_release_in_updates_is_installed_and_started_with_its_earlier_settings(self):
        write(STICK / "updates/driftos-0.0.8.zip", zipped(package({
            "app/driftos": program(), "app/app.ini": "data=data\nconf=driftos.conf\nprefix=DRIFTOS_\n"})))
        write(STICK / "hdslaveos-sp16-data/hdslaveos-sp16/Settings/old.txt", "mine")
        # The made-up program is one for the SP-16, which a PC cannot run
        write(TEST / "script", APP.format(name="driftos", body=LOOP))
        (TEST / "script").chmod(0o755)
        self.wrap(f'if [ "$1" = menu ]; then {TEST}/image/real "$@"; rc=$?; '
                  f'sed -i "s#^BM_EXE=.*#BM_EXE={TEST}/script#" {STAGE}/choice.sh; exit $rc; fi')
        self.start("p")
        self.until(lambda: (STICK / "driftos.env").exists())
        env = text(STICK / "driftos.env")
        self.assertIn(f"BOOTMENU_APP_DIR={STICK}/apps/driftos\n", env)
        self.assertIn(f"HOME={STICK}/data\n", env)
        self.assertIn("BOOTMENU_STORAGE_ID=hdslaveos-sp16\n", env)
        self.assertTrue((STICK / "data/hdslaveos-sp16/Settings/old.txt").exists())
        self.assertFalse((STICK / "updates/driftos-0.0.8.zip").exists() or (STICK / "hdslaveos-sp16-data").exists())

    # ---- switching off ----
    def switch_off(self, body, *wanted):
        """A program that ends with `body` switches the unit off: the panel is asked once the stick is unmounted."""
        self.program("player", f'if [ ! -e "$BOOTMENU_STICK/asked" ]; then : > "$BOOTMENU_STICK/asked"; {body}\nfi\n'
                               f': > {TEST}/goes-on\n{LOOP}')
        (TEST / "goes-on").unlink(missing_ok=True)
        (TEST / "asked").unlink(missing_ok=True)
        (STICK / "asked").unlink(missing_ok=True)
        run(STAGE / "ctl.sh", "run", "player")
        self.until(self.asked, 40)
        asked = self.asked()[0]
        self.assertEqual(re.sub(r"/dev/bootmenu/power\.\w+/", "", asked), f"unmounted --standby{''.join(' ' + w for w in wanted)}")

    def test_every_way_in_which_a_program_switches_off(self):
        self.edit_runner("late=$((late + 1)); most=30", "late=$((late + 1)); most=3")
        write(TEST / "standby", "2")  # and each time POWER goes back on
        write(TEST / "power", "2")
        self.start()
        self.until(lambda: text(STAGE / "state").strip() == "menu")
        ready = '"$BOOTMENU_STANDBY_READY"'
        frame = f'head -c 128 /dev/zero > {ready}.panel; '
        for body, *wanted in (
                (f": > {ready}; exit 76",),  # DriftOS 0.0.3 and other programs
                (f"echo keep-timer > {ready}; exit 76", "--keep-timer"),
                (f"{frame}echo panel-power > {ready}; exit 76", "--panel-power", "ready.panel"),
                (f"{frame}echo panel-software > {ready}; exit 76", "--panel-software", "ready.panel"),
                (f": > {ready}.power; : > {ready}; exit 76", "--check-power"),  # no link to hand over
                (f"echo 'it hung' > {ready}.power; : > {ready}; exit 76", "--check-power"),
                (f": > {ready}; trap '' TERM; while :; do sleep 1; done",)):  # saved, but it does not end
            with self.subTest(body):
                self.switch_off(body, *wanted)
                self.until_log("the boot stick is back; resuming")
                if "exit 76" in body:  # it was only closed for the switch-off
                    self.until((TEST / "goes-on").exists)  # or it would take the next one's turn
                    self.assertEqual(text(STAGE / "state").strip(), "app player")
        self.assertNotIn("--message player", text(TEST / "menus"))

    def test_a_program_that_crashes_while_power_goes_off(self):
        write(TEST / "power", "2")
        self.program("player", f'echo 0 > {TEST}/power; exit 9')
        self.start("p")
        self.until(lambda: "--start again" in text(TEST / "menus"), 30)  # this panel never switches off
        self.assertEqual(self.asked(), ["unmounted --standby --check-power"] * 4 + ["unmounted --standby"])
        self.assertTrue((STICK / "apps").exists())

    def test_a_damaged_receipt_leaves_it_to_the_switch(self):
        write(TEST / "power", "2")
        ready = '"$BOOTMENU_STANDBY_READY"'
        frame = f"head -c 128 /dev/zero > {ready}.panel; "
        self.start()
        self.until(lambda: text(TEST / "menus"))
        for i, receipt in enumerate((f"echo panel-pow > {ready}", f"echo panel-power > {ready}", f"{frame}: > {ready}",
                                     f"{frame}printf 'panel-power\\n\\n' > {ready}", f"{frame}printf panel-software > {ready}",
                                     f"{frame}echo keep-timer > {ready}", f"head -c 127 /dev/zero > {ready}.panel; echo panel-power > {ready}")):
            self.program("player", receipt + "; exit 76")
            run(STAGE / "ctl.sh", "run", "player")
            self.until(lambda n=i + 1: self.log().count("incomplete receipt; POWER decides") >= n and text(TEST / "menus").count("again") == n)
        self.assertEqual(self.asked(), [])  # it is on
        write(TEST / "power", "0")
        run(STAGE / "ctl.sh", "run", "player")
        self.until(self.asked)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")

    def test_a_stick_that_stays_busy_does_not_keep_the_unit_on(self):
        (STICK / "held").mkdir()
        run("mount", "-t", "tmpfs", "tmpfs", STICK / "held")  # nothing that can be ended
        self.program("player", 'echo mine > "$BOOTMENU_STICK/late"; echo keep-timer > "$BOOTMENU_STANDBY_READY"; exit 76')
        self.start("p")
        self.until(self.asked, 60)
        self.assertEqual(self.asked()[0], "mounted --standby --keep-timer")
        self.until_log("the boot stick is back; resuming")
        self.assertIn("cannot unmount", self.log())
        self.until(lambda: text(TEST / "menus").count("--start again"))
        self.assertNotRegex(text(TEST / "menus"), "--message [A-Za-z]")  # never an error message about it
        self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "0")

    def test_storage_that_a_program_left_busy(self):
        self.program("player", 'setsid sleep 300 > /root/data/late &')  # one of its group would be ended
        self.program("tuner")
        self.start("p")
        self.until_log("player ended with code 0")
        run(STAGE / "ctl.sh", "run", "tuner")
        self.until(lambda: "--message App storage is still busy" in text(TEST / "menus"))
        self.assertFalse((STICK / "tuner.env").exists())  # never over it
        sh("pkill -9 -f 'sleep 300'")
        run(STAGE / "ctl.sh", "run", "tuner")
        self.until(lambda: (STICK / "tuner.env").exists())
        self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "1")

    def test_a_helper_that_a_program_left_behind_is_ended(self):
        self.program("player", '( trap "" TERM; exec setsid sleep 300 < "$BOOTMENU_STICK/apps/player/app.ini" ) &\nsleep 0.5\n'
                               'echo keep-timer > "$BOOTMENU_STANDBY_READY"; exit 76')
        self.start("p")
        self.until(self.asked, 40)
        self.assertEqual(self.asked()[0], "unmounted --standby --keep-timer")
        self.assertIn("still uses the stick: SIGKILL", self.log())

    def test_a_helper_with_a_file_in_the_programs_data_is_ended(self):
        self.program("player", '( cd /; exec setsid sleep 300 > /root/data/late ) &\nsleep 0.5\n'
                               'echo keep-timer > "$BOOTMENU_STANDBY_READY"; exit 76')
        self.start("p")
        self.until(self.asked, 40)
        self.assertEqual(self.asked()[0], "unmounted --standby --keep-timer")

    def test_power_goes_off_and_the_stick_is_pulled(self):
        """In either order, and also when nothing runs but the menu: the unit still goes off."""
        saves = f'while [ "$(cat {TEST}/power)" != 0 ]; do sleep 0.1; done; sleep 6; : > "$BOOTMENU_STANDBY_READY"; exit 76'
        for running in (saves, None):
            with self.subTest(running):
                write(TEST / "power", "2")
                (TEST / "asked").unlink(missing_ok=True)
                (TEST / "menus").unlink(missing_ok=True)
                if running:
                    self.program("player", running)
                    write(STICK / "bootmenu.next", "player\n")
                self.start()
                self.until(lambda r=running: (STICK / "player.env").exists() if r else text(TEST / "menus"))
                write(STAGE / "power.on", "")  # what the menu notes
                if running:
                    write(TEST / "power", "0")
                    time.sleep(1)
                self.pull()
                write(TEST / "power", "0")
                self.until(self.ended, 60)
                self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
                self.assertEqual(len(self.stocks()), 1)  # this panel never switches off
                self.assertEqual(len(self.asked()), 5)
                self.plug_in()

    def test_the_menu_crashes_while_power_goes_off(self):
        write(TEST / "power", "2")
        write(TEST / "standby", "2")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        write(STAGE / "power.on", "")
        write(TEST / "power", "0")
        sh(f"kill -SEGV $(cat {STAGE}/child.pid)")
        self.until(self.asked, 40)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.until(lambda: "--start again" in text(TEST / "menus"))
        self.until(lambda: not self.stocks())  # that menu stops it, once it has no file open

    def test_power_goes_off_while_a_program_loads(self):
        """The program does not look at the switch as it starts. In the first case the stick stalls."""
        write(TEST / "standby", "2")
        self.program("tuner")
        self.wrap(f'if [ "$1" = load ]; then n=$(cat {TEST}/stall); echo x > {TEST}/loading; sleep $n; fi')
        for power, stall in (("2", 60), ("2", 1), ("0", 0)):  # the last: it was off before
            with self.subTest(stall):
                write(TEST / "power", power)
                (TEST / "asked").unlink(missing_ok=True)
                (TEST / "loading").unlink(missing_ok=True)
                write(TEST / "stall", str(stall))
                write(STICK / "bootmenu.next", "tuner\n")
                self.start()
                self.until(lambda: (TEST / "loading").exists())
                write(TEST / "stall", "0")
                write(TEST / "power", "0")
                self.until(self.asked, 40)
                self.assertFalse((STICK / "tuner.env").exists())
                self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
                write(TEST / "power", "2")  # on again: the program is started after all
                self.until(lambda: (STICK / "tuner.env").exists(), 40)
                self.pull()
                self.until(self.ended)
                self.plug_in()
                (STICK / "tuner.env").unlink()

    def test_a_stick_that_stalls_does_not_keep_the_unit_on(self):
        """As a program's folder is made, and as it is taken off /root/data."""
        stalls = f"echo x > {TEST}/stalled; while [ -e {TEST}/stalls ]; do sleep 0.1; done"
        self.stand_in("runner.sh", "mkdir", f'case "$*" in *{STICK}/data/new) {stalls} ;; esac')
        self.stand_in("runner.sh", "umount", f'case "$*" in /root/data) {stalls} ;; esac')
        write(TEST / "standby", "2")
        write(TEST / "power", "2")
        self.program("one", "sleep 1", "data=data/new\n")
        self.program("two", "sleep 1")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        for name in ("one", "two"):
            with self.subTest(name):
                for file in ("asked", "stalled"):
                    (TEST / file).unlink(missing_ok=True)
                write(TEST / "stalls", "")
                run(STAGE / "ctl.sh", "run", name)
                self.until(lambda: (TEST / "stalled").exists())
                time.sleep(5)
                self.assertEqual(self.asked(), [])
                write(TEST / "power", "0")
                self.until(self.asked, 40)
                self.assertRegex(self.asked()[0], "mounted --standby --check-power$")
                (TEST / "stalls").unlink()
                write(TEST / "power", "2")
                self.until(lambda: text(STAGE / "state").strip() == "menu", 40)
                self.until(lambda: sh("grep -c ' /root/data ' /proc/mounts") == "0")

    def test_no_room_for_the_mark_of_a_power_off(self):
        """RAM can be full. The session goes on all the same."""
        write(TEST / "menu-waits", "")
        write(TEST / "menu-power", "")
        write(TEST / "standby", "2")
        self.start()
        self.until(lambda: text(TEST / "menus"))
        (STAGE / "standby-in-progress").symlink_to("/nowhere/at-all")
        write(TEST / "standby-takes", "4")
        (TEST / "menu-waits").unlink()
        self.until(self.asked)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.until(lambda: "--start again" in text(TEST / "menus"))
        self.assertNotIn("the stick is gone", self.log())  # not taken for a pulled one

    def test_the_session_dies_while_a_program_runs(self):
        """The watcher does the rest: for a program that ends to be switched off, and for one that hangs then."""
        self.edit_runner("late=$((late + 1)); most=30", "late=$((late + 1)); most=3")
        off = f'while [ "$(cat {TEST}/power)" != 0 ]; do sleep 0.1; done; : > "$BOOTMENU_STANDBY_READY"; '
        for body in (off + "exit 76", f"trap '' TERM; {off}{LOOP}"):
            with self.subTest(body):
                write(TEST / "power", "2")
                (TEST / "asked").unlink(missing_ok=True)
                (STICK / "player.env").unlink(missing_ok=True)
                self.program("player", body)
                write(STICK / "bootmenu.next", "player\n")
                self.start()
                self.until(lambda: (STICK / "player.env").exists())
                sh(f"kill -9 $(cat {STAGE}/runner.pid)")
                time.sleep(3)
                self.assertEqual(self.asked(), [])
                self.assertEqual(self.stocks(), [])  # not beside the program
                write(TEST / "power", "0")
                self.until(self.asked, 40)
                self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
                self.until(self.ended, 60)  # this panel never switches off
                self.assertEqual(len(self.asked()), 5)
                self.assertEqual(len(self.stocks()), 1)
                self.assertEqual(sh("grep -c ' /root/data ' /proc/mounts"), "0")

    def test_power_at_the_menu(self):
        self.program("tuner")
        self.stand_in("runner.sh", "sync", f"cut -d' ' -f1 /proc/uptime >> {TEST}/syncs")
        write(STICK / "bootmenu.conf", "timeout=1\n")
        write(TEST / "menu-power", "")
        write(TEST / "standby", "2")  # on again before the panel cut the power
        self.start()
        self.until(lambda: text(TEST / "menus").count("--start again"))
        self.assertEqual(self.asked(), ["unmounted --standby --check-power"])
        self.assertTrue((STICK / "apps").exists())  # the same stick is back
        self.assertFalse((STICK / "tuner.env").exists())  # and nothing starts by itself the second time
        self.assertEqual(sh(f"grep -c ' {STICK} ' /proc/mounts"), "1")
        self.assertIn("releasing", text(LOG))  # the log got there before the unmount
        asked = float(text(TEST / "asked-at"))
        self.assertGreater(asked - max(t for t in map(float, text(TEST / "syncs").split()) if t < asked), 0.9)  # time to land

    # ---- Linux 6.12 ----
    def ember612(self):
        root = TEST / "sys-root"
        for cpu in range(1, 4):
            write(root / f"sys/devices/system/cpu/cpu{cpu}/online", "1\n")
        write(root / "sys/class/net/eth0/address", "00:11:22:33:44:55\n")
        for name in ("ubi7", "ubi7_0", "ubi11", "ubi11_0"):
            (root / "sys/class/ubi" / name).mkdir(parents=True)
        write(root / "sys/class/ubi/version", "1\n")
        self.program("sp16app612", ini="kernel=6.12\ndata=data/sp16app\nsplash=splash.bmp\ncmdline=quiet loglevel=3\n")
        write(STICK / "apps/sp16app612/splash.bmp", "BM no picture")
        for name, content in (("zImage-sp16-dtb", os.urandom(300_000)), ("kexec_ram.ko", b"a loader")):
            write(STICK / "kernel" / name, content)
            write(STICK / "kernel" / f"{name}.sha256", f"{sha256(content).hexdigest()}  {name}\n")
        return root, {"BOOTMENU_ROOT": str(root)}

    def loader(self, content):
        write(STICK / "kernel/kexec_ram.ko", content)
        write(STICK / "kernel/kexec_ram.ko.sha256", f"{sha256(content).hexdigest()}  kexec_ram.ko\n")

    def writable(self):
        return "rw" in sh(f"awk '$2 == \"{STICK}\" {{ print $4 }}' /proc/mounts").split(",")

    def test_a_program_that_brings_linux_612(self):
        root, env = self.ember612()
        self.leave_image_mounted()
        self.start("p", **env)
        self.until(lambda: (root / "loaded").exists())
        size, parameters = text(root / "loaded").splitlines()
        self.assertEqual(size, "8")
        self.assertRegex(parameters, r'^image_path=/dev/bootmenu/run/linux.img atags_addr=0 cmdline="nohz_full=3 rcu_nocbs=3 panic=10 '
                                     r'sp16_app=sp16app612 sp16_source=usb sp16_folder= sp16_contract=0.2 '
                                     r'sp16_splash=apps/sp16app612/splash.bmp imx_ipu_v3.boot_display_hold_ms=4000 '
                                     r'pwm_bl.keep_running=1 loglevel=5 quiet loglevel=3( sp16_ip=\d+\.\d+\.\d+\.\d+/\d+)? '
                                     r'fec.macaddr=0x00,0x11,0x22,0x33,0x44,0x55" wdt_timeout_sec=60$')
        self.assertFalse(self.writable())
        self.assertEqual([text(root / f"sys/devices/system/cpu/cpu{i}/online")[0] for i in (1, 2, 3)], ["0"] * 3)
        log = text(LOG)
        self.assertIn("its loader, 8 bytes, are good", log)  # on the stick before it was closed
        self.assertNotIn("0x44", log)  # nothing that names this unit
        self.assertNotIn("sp16_ip", log)
        self.assertEqual(self.stocks(), [])

    def test_linux_612_waits_for_a_start_menu_inside_the_unit(self):
        """That one counts a start as a bad one until half a minute after the unit is up. After three it never starts again."""
        root, env = self.ember612()
        count = root / "mnt/emmc/sp16boot/bootfail"
        self.loader(b"a loader, parm=fb_handover:take over the picture")
        write(root / "proc/uptime", "31.20 9.10\n")
        write(count, "1\n")
        self.start("p", **env)
        self.until_log("start sp16app612 with Linux 6.12")
        time.sleep(3)
        self.assertFalse((root / "loaded").exists())
        self.assertTrue(self.writable())
        write(count, "0\n")
        self.until(lambda: (root / "loaded").exists())
        self.assertRegex(text(root / "loaded"), r'" wdt_timeout_sec=60 fb_handover=1\n$')
        self.assertRegex(text(LOG), r"the start menu inside the unit counts 0, after [3-6] s")

    def test_a_loader_that_wants_to_know_about_the_internal_flash(self):
        """It refuses to start the new Linux when it is not told how many drives there are, or when the number is wrong."""
        root, env = self.ember612()
        self.loader(b"a loader\0parm=ubi_devices:how many\0parm=bands:its colours\0")
        self.start("p", **env)
        self.until(lambda: (root / "loaded").exists())
        self.assertRegex(text(root / "loaded"), r'" wdt_timeout_sec=60 ubi_devices=2 bands=0\n$')

    def test_a_loader_that_wants_to_know_and_no_internal_flash(self):
        root, env = self.ember612()
        shutil.rmtree(root / "sys/class/ubi")
        self.loader(b"a loader\0parm=ubi_devices:how many\0")
        self.start("p", **env)
        self.until_log("the unit's internal flash was not found")
        self.assertFalse((root / "loaded").exists())
        self.assertTrue(self.writable())
        self.assertEqual([text(root / f"sys/devices/system/cpu/cpu{i}/online")[0] for i in (1, 2, 3)], ["1"] * 3)

    def test_linux_612_does_not_wait_for_a_count_that_stays(self):
        root, env = self.ember612()
        time.sleep(max(0, 151 - float(text("/proc/uptime").split()[0])))
        (root / "proc").mkdir()
        (root / "proc/uptime").symlink_to("/proc/uptime")  # the kernel's own, a file with the size 0
        write(root / "mnt/emmc/sp16boot/bootfail", "3\n")
        self.start("p", **env)
        self.until(lambda: (root / "loaded").exists(), 10)
        self.assertEqual(text(root / "mnt/emmc/sp16boot/bootfail"), "3\n")
        self.assertIn("counts 3", text(LOG))

    def test_power_goes_off_while_linux_612_waits(self):
        """Two that ask the panel at once stop each other's timer: the runner does it while the files are read, which takes
        longer here than it waits before it asks, and Linux's starter from then on."""
        root, env = self.ember612()
        write(root / "proc/uptime", "31.20 9.10\n")
        write(root / "mnt/emmc/sp16boot/bootfail", "1\n")
        write(TEST / "power", "2")
        write(TEST / "power-takes", "2")
        self.start("p", BOOTMENU_FAILS="slow", **env)
        self.until((root / "panel").exists)
        time.sleep(8)
        self.assertEqual(text(TEST / "two-at-the-panel"), "")
        self.assertEqual(self.asked(), [])
        write(root / "power-off", "")
        self.until(self.asked, 5)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertFalse((root / "loaded").exists())

    def test_power_goes_off_while_linux_612_is_read(self):
        root, env = self.ember612()
        write(TEST / "power", "2")
        self.start("p", BOOTMENU_FAILS="slow", **env)
        self.until_log("start sp16app612 with Linux 6.12")
        write(TEST / "power", "0")
        self.until(self.asked, 10)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertFalse((root / "panel").exists())

    def test_linux_612_does_not_start(self):
        root, env = self.ember612()
        for step, why, reads_closed in (("load", "the kernel's loader did not work", True), ("system", "this unit has Linux 6.1.0", False)):
            with self.subTest(step):
                (TEST / "menus").unlink(missing_ok=True)
                self.start("p", BOOTMENU_FAILS=step, **env)
                self.until(lambda w=why: w in text(TEST / "menus"))
                self.assertEqual("drives are read-only" in text(STAGE / "run.log"), reads_closed)
                self.assertTrue(self.writable())
                self.assertEqual([text(root / f"sys/devices/system/cpu/cpu{i}/online")[0] for i in (1, 2, 3)], ["1"] * 3)
                self.assertIn("--start again", text(TEST / "menus"))
                self.pull()
                self.until(self.ended)
                self.plug_in()
        write(STICK / "kernel/kexec_ram.ko", "a l0ader")
        (TEST / "menus").unlink()
        self.start("p", **env)
        self.until(lambda: "kexec_ram.ko is damaged" in text(TEST / "menus"))

    def test_a_file_that_is_open_a_moment_longer_than_linux_612_waits(self):
        root, env = self.ember612()
        with open(STICK / "held", "w", encoding="ascii"):
            self.start("p", **env)
            self.until_log(f"{STICK} stays writable")
            self.assertFalse((root / "loaded").exists())
        self.until(lambda: (root / "loaded").exists())
        self.assertFalse(self.writable())

    def test_linux_612_does_not_start_while_a_computer_has_the_storage(self):
        root, env = self.ember612()
        (root / "sys/module/g_mass_storage2").mkdir(parents=True)
        self.start("p", **env)
        self.until(lambda: "did not start: a computer uses the storage" in text(TEST / "menus"))
        self.assertFalse((root / "loaded").exists())
        self.assertTrue(self.writable())

    def test_power_goes_off_while_a_stick_stalls_linux_612(self):
        root, env = self.ember612()
        write(TEST / "power", "2")
        self.start("p", BOOTMENU_FAILS="stall", **env)
        self.until((root / "panel").exists)
        time.sleep(3)
        write(TEST / "power", "0")
        self.until(self.asked, 40)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertFalse((root / "loaded").exists())

    def test_power_goes_off_while_linux_612_starts(self):
        root, env = self.ember612()
        self.start("p", BOOTMENU_FAILS="power", **env)
        self.until(self.asked, 40)
        self.assertEqual(self.asked()[0], "unmounted --standby --check-power")
        self.assertFalse((root / "loaded").exists())


def inside(program, name, loop):
    """In processes and mounts of its own"""
    global PROGRAM, LOOP_DEVICE
    PROGRAM, LOOP_DEVICE = program.read_bytes(), loop
    run("mount", "-t", "proc", "proc", "/proc")
    for folder in ("/run", "/root", "/tmp", "/media", "/mnt"):
        Path(folder).mkdir(exist_ok=True)
        run("mount", "-t", "tmpfs", "tmpfs", folder)
    TEST.mkdir()
    dev = TEST / "dev"
    dev.mkdir()
    run("mount", "-t", "tmpfs", "-o", "mode=755", "tmpfs", dev)
    for node, major, minor in (("null", 1, 3), ("zero", 1, 5), ("full", 1, 7), ("random", 1, 8), ("urandom", 1, 9)):
        run("mknod", "-m", "666", dev / node, "c", major, minor)
    (dev / "fd").symlink_to("/proc/self/fd")
    run("mount", "--move", dev, "/dev")
    busybox = shutil.which("busybox")
    run("mount", "--bind", busybox, os.path.realpath("/bin/sh"))  # the unit's shell
    result = unittest.TextTestRunner(verbosity=0).run(unittest.defaultTestLoader.loadTestsFromName(name, Session))
    sys.stdout.flush()
    os._exit(0 if result.wasSuccessful() and result.testsRun == 1 else 1)


def main():
    program, names = Path(sys.argv[1]).resolve(), sys.argv[2:]
    if names[:1] == ["--inside"]:
        inside(program, *names[1:])
    names = names or unittest.defaultTestLoader.getTestCaseNames(Session)

    def one(name):
        begun = time.time()
        with tempfile.NamedTemporaryFile(prefix="launcher-stick-") as image:
            run("truncate", "-s", "80M", image.name)
            subprocess.run(["mkfs.vfat", "-F", "32", "-s", "1", image.name], check=True, stdout=subprocess.DEVNULL)
            loop = subprocess.run(["losetup", "-f", "--show", image.name], check=True, capture_output=True, text=True).stdout.strip()
            try:
                done = subprocess.run(["unshare", "-m", "-p", "-f", "--kill-child", "--propagation", "private", sys.executable, __file__,
                                       str(program), "--inside", name, loop], capture_output=True, text=True, check=False, timeout=200)
            finally:
                run("losetup", "-d", loop)
        return name, done, time.time() - begun

    failed = 0
    with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", "8"))) as pool:
        for name, done, seconds in pool.map(one, names):
            print(f"{'ok  ' if done.returncode == 0 else 'FAIL'} {name} ({seconds:.0f} s)", flush=True)
            if done.returncode or os.environ.get("SHOW_LOG"):
                failed += done.returncode != 0
                print(done.stdout + done.stderr)
    print(f"{len(names)} sessions, {failed} failed")
    return failed != 0


if __name__ == "__main__":
    sys.exit(main())
