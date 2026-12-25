"""Status calls while the card is saturated by the install."""
import os
import subprocess
import time
from pathlib import Path

import pytest

from test_agent_e2e import Device, keys, make_swu, pb, wait_phase  # noqa: F401

LIMIT = 0.1


@pytest.fixture(scope="module")
def shim(tmp_path_factory):
    so = tmp_path_factory.mktemp("shim") / "slow_disk.so"
    subprocess.run(["gcc", "-shared", "-fPIC", "-O1", "-o", str(so), str(Path(__file__).with_name("slow_disk.c")), "-ldl"],
                   check=True)
    return so


@pytest.fixture()
def sdev(pb, tmp_path, keys, shim, monkeypatch):  # noqa: F811
    speed = tmp_path / "ms"
    speed.write_text("0")

    class SlowDevice(Device):
        def start(self):
            with monkeypatch.context() as m:
                m.setenv("LD_PRELOAD", str(shim))
                m.setenv("SLOW_ROOT", str(self.root))
                m.setenv("SLOW_FILE", str(speed))
                super().start()

    d = SlowDevice(pb, tmp_path, keys[0], keys[1])
    d.speed = speed
    yield d
    speed.write_text("0")
    d.sw.hold.set()
    d.close()


def poll(dev, package_id, seconds):
    """What instr-ota asks for one status answer, again and again."""
    slowest, last, end = 0, None, time.monotonic() + seconds
    while time.monotonic() < end:
        for call in (lambda: dev.stub.GetLayout(dev.pb.GetLayoutRequest()),
                     lambda: dev.stub.GetUploadStatus(dev.pb.UploadStatusRequest(upload_id=package_id)),
                     lambda: dev.stub.GetInfo(dev.pb.GetInfoRequest())):
            t = time.monotonic()
            r = call()
            slowest = max(slowest, time.monotonic() - t)
            last = r if hasattr(r, "slot_a") else last
            if hasattr(r, "exists"):
                assert r.exists and r.complete and r.received_bytes > 0
            if hasattr(r, "hostname"):
                assert r.os_version and r.uptime_seconds > 0
        time.sleep(0.05)
    return slowest, last


def test_status_during_install_does_not_wait_for_the_disk(sdev, tmp_path, keys):  # noqa: F811
    p = sdev.pb
    pkg = sdev.upload(make_swu(tmp_path / "s.swu", keys[0], version="1.5.0")).package_id
    sdev.sw.hold.clear()
    sdev.stub.StartInstall(p.StartInstallRequest(package_id=pkg))
    assert wait_phase(sdev, p.PHASE_WRITING_ROOTFS) == p.PHASE_WRITING_ROOTFS
    sdev.speed.write_text("700")
    slowest, l = poll(sdev, pkg, 6)
    assert slowest < LIMIT, f"slowest answer {slowest:.2f} s"
    assert l.install_phase == p.PHASE_WRITING_ROOTFS and l.slot_a.running and l.home.size_bytes > 0
    assert Path(str(sdev.speed) + ".log").read_text()  # the disk really was slow

    # The end is reported together with its result: never "done" with the state from before.
    sdev.speed.write_text("60")
    sdev.sw.hold.set()
    end = time.monotonic() + 60
    while time.monotonic() < end:
        t = time.monotonic()
        l = sdev.stub.GetLayout(p.GetLayoutRequest())
        assert time.monotonic() - t < LIMIT
        if l.install_phase == p.PHASE_DONE_AWAITING_REBOOT:
            break
    assert l.install_phase == p.PHASE_DONE_AWAITING_REBOOT
    assert l.slot_b.next_boot and l.slot_b.health == p.SLOT_HEALTH_PENDING_BOOT and l.slot_b.os_version == "1.5.0"


def test_fast_disk_gives_the_current_state(sdev):
    """No answer from memory when the disk can answer in time."""
    for marker in (True, False, True):
        f = sdev.root / "boot/upgrade_pending"
        f.touch() if marker else f.unlink()
        assert sdev.stub.GetLayout(sdev.pb.GetLayoutRequest()).boot_state.upgrade_pending == marker
