#!/usr/bin/env python3
"""Create a fake device root for running `zion-ota-agent --root DIR` on a dev machine.

    make_fake_root.py DIR [--slot a|b] [--state confirmed|trial|pending]
"""
import argparse
import os
import shutil
import uuid
from pathlib import Path


def w(root: Path, rel: str, text: str = "") -> None:
    p = root / rel.lstrip("/")
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--slot", choices="ab", default="a", help="slot the device booted from")
    ap.add_argument("--state", choices=["confirmed", "trial", "pending"], default="confirmed")
    ap.add_argument("--version", default="1.4.0")
    a = ap.parse_args()
    root = Path(a.dir)
    root.mkdir(parents=True, exist_ok=True)

    devs = {"boot": "sda1", "rootfs-a": "sda2", "rootfs-b": "sda3", "pst": "sda4", "home": "sda5"}
    sizes_mib = {"sda1": 512, "sda2": 2048, "sda3": 2048, "sda4": 2048, "sda5": 8192}
    (root / "dev/disk/by-partlabel").mkdir(parents=True, exist_ok=True)
    for label, dev in devs.items():
        w(root, f"dev/{dev}")
        link = root / "dev/disk/by-partlabel" / label
        if link.is_symlink() or link.exists():
            link.unlink()
        os.symlink(f"../../{dev}", link)
        w(root, f"sys/class/block/{dev}/size", f"{sizes_mib[dev] * 2048}\n")

    run_dev = "sda2" if a.slot == "a" else "sda3"
    w(root, "proc/self/mountinfo",
      f"1 0 8:2 / / rw - ext4 /dev/{run_dev} rw\n"
      "2 1 8:1 / /boot rw - vfat /dev/sda1 rw\n"
      "3 1 8:4 / /pst rw - ext4 /dev/sda4 rw\n"
      "4 1 8:5 / /home rw - ext4 /dev/sda5 rw\n")
    w(root, "etc/hostname", "zion-kr260\n")
    w(root, "etc/os-release", f'PRETTY_NAME="Zion OS {a.version}"\nVERSION_ID="{a.version}"\n')
    w(root, "etc/machine-id", "0123456789abcdef0123456789abcdef\n")
    w(root, "etc/swupdate/swupdate.cfg", 'identify: { name = "zion"; hardware-revision = "kv260-1.0"; };\n')
    w(root, "etc/hwrevision", "zion kv260-1.0\n")
    w(root, "proc/device-tree/model", "Xilinx Kria KR260 Robotics Starter Kit\0")
    w(root, "proc/sys/kernel/osrelease", "6.12.0-xilinx\n")
    w(root, "proc/uptime", "4242.00 9000.00\n")
    (root / "boot").mkdir(exist_ok=True)
    (root / "home").mkdir(exist_ok=True)
    (root / "pst").mkdir(exist_ok=True)
    # a new boot: fresh boot id, empty /run
    w(root, "proc/sys/kernel/random/boot_id", f"{uuid.uuid4()}\n")
    shutil.rmtree(root / "run", ignore_errors=True)

    for m in ("slot_b", "upgrade_pending", "boot_state", "boot_ok"):
        (root / "boot" / m).unlink(missing_ok=True)
    if a.slot == "b":
        w(root, "boot/slot_b")
    if a.state == "trial":
        w(root, "boot/upgrade_pending")
        w(root, "boot/boot_state", f"slot={a.slot}\ntries_remaining=2\nconfirmed=false\n")
    elif a.state == "pending":
        # installed into the other slot, not booted yet
        other = "b" if a.slot == "a" else "a"
        if other == "b":
            w(root, "boot/slot_b")
        else:
            (root / "boot/slot_b").unlink(missing_ok=True)
        w(root, "boot/upgrade_pending")
        w(root, "boot/boot_state", f"slot={other}\ntries_remaining=3\nconfirmed=false\n")
    print(root)


if __name__ == "__main__":
    main()
