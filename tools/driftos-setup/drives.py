"""Only offer externally attached FAT32 volumes. No format, unmount or disk writes."""
from __future__ import annotations

from dataclasses import dataclass
import json
import os
from pathlib import Path
import plistlib
import subprocess
import sys

from setup_core import Refused


@dataclass(frozen=True)
class Drive:
    root: Path
    ident: str
    label: str


def command(args):
    return subprocess.check_output(args, timeout=15, encoding=None,
                                   stderr=subprocess.DEVNULL)


def mac_drives():
    for p in Path("/Volumes").iterdir():
        if p.is_symlink() or not p.is_dir():
            continue
        try:
            d = plistlib.loads(command(["/usr/sbin/diskutil", "info", "-plist", str(p)]))
            if (d.get("MountPoint") != str(p) or d.get("Internal") is not False
                    or d.get("BusProtocol") != "USB"
                    or d.get("FilesystemName", "").upper() not in ("MS-DOS FAT32", "FAT32")
                    and d.get("FileSystemPersonality", "").upper() not in ("MS-DOS FAT32", "FAT32")):
                continue
            if not d.get("VolumeUUID") or not d.get("DeviceIdentifier"):
                continue
            yield Drive(p, d["DeviceIdentifier"] + ":" + d["VolumeUUID"], d.get("VolumeName", p.name))
        except (OSError, subprocess.SubprocessError, ValueError):
            continue


def windows_drives():
    script = ("[Console]::OutputEncoding = [Text.UTF8Encoding]::new(); Get-Volume | Where-Object { $_.DriveLetter -and $_.FileSystem -eq 'FAT32' } | "
              "ForEach-Object { $v = $_; $p = Get-Partition -DriveLetter $v.DriveLetter; "
              "$d = Get-Disk -Number $p.DiskNumber; "
              "if ($d.BusType -eq 'USB' -and !$d.IsBoot -and !$d.IsSystem -and $v.UniqueId) { "
              "[pscustomobject]@{ letter=[string]$v.DriveLetter; id=$v.UniqueId; "
              "label=$v.FileSystemLabel } } } | ConvertTo-Json -Compress")
    raw = command(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script])
    if not raw.strip():
        return
    data = json.loads(raw)
    for d in data if isinstance(data, list) else [data]:
        letter = d["letter"]
        if len(letter) == 1 and letter in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
            yield Drive(Path(letter + ":\\"), d["id"], d.get("label") or letter)


def linux_drives():
    raw = command(["lsblk", "--json", "--output", "NAME,TYPE,TRAN,RM,HOTPLUG,FSTYPE,FSVER,UUID,LABEL,MOUNTPOINTS"])
    def walk(node, external=False):
        ext = external or (node.get("type") == "disk" and
                           node.get("tran") == "usb")
        if (ext and node.get("fstype") == "vfat" and node.get("fsver") == "FAT32" and
                node.get("uuid")):
            for mount in node.get("mountpoints") or []:
                if mount and mount != "/" and Path(mount).is_mount():
                    yield Drive(Path(mount), node["name"] + ":" + node["uuid"], node.get("label") or Path(mount).name)
        for child in node.get("children", []):
            yield from walk(child, ext)
    for node in json.loads(raw)["blockdevices"]:
        yield from walk(node)


def list_drives():
    impl = mac_drives if sys.platform == "darwin" else windows_drives if os.name == "nt" else linux_drives
    return list(impl())


def confirm(drive):
    if drive not in list_drives():
        raise Refused("The selected FAT32 USB stick has disconnected or changed. No further writes attempted.")
