"""Run a finished Setup download with no network and install its included stick package.

    python offline_check.py DOWNLOAD [--stick-package FOLDER]

Extracts the Mac ZIP or Linux archive, or uses the Windows EXE as it is, cuts that program's network
and runs its --offline-test. With --stick-package, also requires the same stick ZIP as in that folder."""
from pathlib import Path
import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile

RULE = "DriftOS Setup offline check"


def firewall(command):
    subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command], check=True, timeout=60)


def offline(args):
    """Prefix a command so that it cannot reach any network. Windows uses a firewall rule instead."""
    if sys.platform == "darwin":
        return ["sandbox-exec", "-p", '(version 1)(allow default)(deny network-outbound (remote ip "*:*"))', *args]
    # A new network namespace has no interfaces. Mapping root needs no privileges.
    return ["unshare", "--map-root-user", "--net", "xvfb-run", "-a", *args]


def run(args):
    args = [str(a) for a in args]
    if sys.platform != "win32":
        return subprocess.run(offline(args), timeout=300).returncode
    # Needs an administrator, as on the CI runners. The rule covers only this copy of the program.
    program = args[0].replace("'", "''")
    firewall("Set-NetFirewallProfile -All -Enabled True; "
             f"New-NetFirewallRule -DisplayName '{RULE}' -Direction Outbound -Action Block -Program '{program}' | Out-Null")
    try:
        return subprocess.run(args, timeout=300).returncode
    finally:
        firewall(f"Remove-NetFirewallRule -DisplayName '{RULE}'")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Test a Setup download with no network")
    parser.add_argument("download", type=Path)
    parser.add_argument("--stick-package", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp).resolve()
        if sys.platform == "darwin":
            subprocess.run(["ditto", "-x", "-k", options.download, tmp], check=True)
            program = tmp / "DriftOS Setup.app/Contents/MacOS/DriftOS Setup"
        elif sys.platform == "win32":
            program = Path(shutil.copy2(options.download, tmp))
        else:
            shutil.unpack_archive(options.download, tmp, filter="data")
            program = tmp / "DriftOS Setup"
        stick = tmp / "stick"
        stick.mkdir()
        code = run([program, "--offline-test", stick])
        result = tmp / "stick-result.txt"
        text = result.read_text(encoding="utf-8") if result.exists() else "No result was written."
        print(text)
        if code:
            sys.exit(f"Offline test failed with exit code {code}")
        if options.stick_package:
            archive, = options.stick_package.glob("driftos-*-stick.zip")
            if hashlib.sha256(archive.read_bytes()).hexdigest() not in text:
                sys.exit(f"Setup does not include {archive.name} from this build")
