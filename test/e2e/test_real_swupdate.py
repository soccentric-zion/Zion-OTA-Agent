"""The agent with the real swupdate 2025.12 daemon and client (built in docker/Dockerfile).

The packages are signed and built like the shipped ones; only the paths point into a fake root.
"""
import gzip
import hashlib
import os
import shutil
import subprocess
import time

import pytest

from test_agent_e2e import Device, cpio_newc, keys, pb, run_install, wait_phase  # noqa: F401

pytestmark = pytest.mark.skipif(not shutil.which("swupdate"), reason="swupdate is not installed (use make test-e2e)")

# Every script is called with preinst, postinst and postfailure.
PRE = '#!/bin/sh\necho "pre-install $1" >> {root}/calls\necho "harmless" >&2\n[ "$1" = preinst ] || exit 0\n'
POST = """#!/bin/sh
echo "post-install $1" >> {root}/calls
[ "$1" = postinst ] || exit 0
printf 'slot=b\\ntries_remaining=3\\nconfirmed=false\\n' > {root}/boot/boot_state
touch {root}/boot/upgrade_pending {root}/boot/slot_b
"""


class RealSwupdate:
    def __init__(self, base, root):
        self.root = root
        self.ctrl_path, self.prog_path = str(base / "sockinstctrl"), str(base / "swupdateprog")
        (base / "swupdate.cfg").write_text("globals: { verbose = true; loglevel = 3; };\n")
        self.proc = subprocess.Popen(
            ["swupdate", "-f", str(base / "swupdate.cfg"), "-k", str(root / "etc/swupdate/swupdate-public.pem"),
             "-H", "zion:kv260-1.0"], env=dict(os.environ, TMPDIR=str(base)),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if os.path.exists(self.ctrl_path) and os.path.exists(self.prog_path):
                return
            time.sleep(0.05)
        raise AssertionError("swupdate did not start")

    def close(self):
        self.proc.kill()
        self.proc.wait()


@pytest.fixture()
def rdev(pb, tmp_path, keys):  # noqa: F811
    d = Device(pb, tmp_path, keys[0], keys[1], swupdate=RealSwupdate, client=shutil.which("swupdate-client"))
    (d.root / "slot-b.img").write_bytes(b"")
    yield d
    d.close()


def package(dev, tmp_path, pre=PRE, post=POST, kernel_dir="boot", corrupt=False):
    files = {"pre-install.sh": pre.replace("{root}", str(dev.root)).encode(),
             "post-install.sh": post.replace("{root}", str(dev.root)).encode(),
             "rootfs.ext4.gz": gzip.compress(os.urandom(200000)), "Image": b"NEWKERNEL" * 100}
    sha = {n: hashlib.sha256(d).hexdigest() for n, d in files.items()}
    desc = f'''software = {{ version = "1.5.0"; hardware-compatibility = [ "kv260-1.0" ];
images: (
 {{ filename = "rootfs.ext4.gz"; type = "raw"; device = "{dev.root}/slot-b.img"; compressed = "zlib"; sha256 = "{sha['rootfs.ext4.gz']}"; }},
 {{ filename = "Image"; type = "rawfile"; path = "{dev.root}/{kernel_dir}/Image-b"; sha256 = "{sha['Image']}"; }} );
scripts: (
 {{ filename = "pre-install.sh"; type = "shellscript"; sha256 = "{sha['pre-install.sh']}"; }},
 {{ filename = "post-install.sh"; type = "shellscript"; sha256 = "{sha['post-install.sh']}"; }} ); }};'''.encode()
    (tmp_path / "desc").write_bytes(desc)
    sig = subprocess.run(["openssl", "dgst", "-sha256", "-sign", str(dev.key), str(tmp_path / "desc")], check=True,
                         capture_output=True).stdout
    if corrupt:
        files["Image"] = b"BADKERNEL" * 100
    swu = tmp_path / "real.swu"
    swu.write_bytes(cpio_newc([("sw-description", desc), ("sw-description.sig", sig), *files.items()]))
    return dev.upload(swu).package_id


def failure(dev, package_id):
    _, ev = run_install(dev, package_id)
    assert ev[-1].phase == dev.pb.PHASE_FAILED, ev[-1]
    l = dev.stub.GetLayout(dev.pb.GetLayoutRequest())
    assert l.slot_a.next_boot and l.recommended_target == dev.pb.SLOT_B and not l.boot_state.upgrade_pending
    return ev[-1].error_code, ev[-1].error


def test_install(rdev, tmp_path):
    p = rdev.pb
    _, ev = run_install(rdev, package(rdev, tmp_path))
    assert ev[-1].phase == p.PHASE_DONE_AWAITING_REBOOT, ev[-1]
    phases = [e.phase for e in ev]
    order = [p.PHASE_PREPARING, p.PHASE_WRITING_ROOTFS, p.PHASE_WRITING_BOOT, p.PHASE_FINALIZING]
    assert [phases.index(x) for x in order] == sorted(phases.index(x) for x in order)
    assert (rdev.root / "calls").read_text().splitlines() == [
        "pre-install preinst", "post-install preinst", "pre-install postinst", "post-install postinst"]
    assert (rdev.root / "slot-b.img").stat().st_size == 200000


def test_preinstall_refuses(rdev, tmp_path):
    pre = PRE + 'echo "[swupdate pre-install] ERROR: /pst is not mounted" >&2\nexit 1\n'
    assert failure(rdev, package(rdev, tmp_path, pre=pre)) == (
        1016, "The package's own checks refused the install: /pst is not mounted")
    assert (rdev.root / "calls").read_text().splitlines()[-1] == "post-install postfailure"


def test_postinstall_fails_after_arming_the_slot(rdev, tmp_path):
    post = POST + "exit 1\n"
    code, text = failure(rdev, package(rdev, tmp_path, post=post))
    assert code == 1017 and text.endswith("could not be activated: the script gave no reason")


def test_corrupt_payload_is_caught_before_anything_is_written(rdev, tmp_path):
    code, text = failure(rdev, package(rdev, tmp_path, corrupt=True))
    assert code == 1010 and text.startswith("The package is damaged: HASH mismatch")
    assert (rdev.root / "slot-b.img").stat().st_size == 0 and not (rdev.root / "calls").exists()


def test_kernel_cannot_be_written(rdev, tmp_path):
    code, text = failure(rdev, package(rdev, tmp_path, kernel_dir="missing"))
    assert code == 1009 and text.startswith("swupdate could not install the package: ") and "Image-b" in text


def test_second_failure_shows_its_own_reason(rdev, tmp_path):
    """swupdate replays the messages of the previous install to a new listener."""
    for why in ("first reason", "second reason"):
        pre = PRE + f'echo "ERROR: {why}" >&2\nexit 1\n'
        assert failure(rdev, package(rdev, tmp_path, pre=pre))[1].endswith(": " + why)
    assert failure(rdev, package(rdev, tmp_path, corrupt=True))[0] == 1010


def test_swupdate_not_running(rdev, tmp_path):
    pkg = package(rdev, tmp_path)
    rdev.sw.close()
    assert failure(rdev, pkg) == (1018, "The update service (swupdate) does not answer.")


def test_agent_restart_with_a_real_daemon(rdev, tmp_path):
    p = rdev.pb
    pkg = package(rdev, tmp_path, pre=PRE + "sleep 3\n")
    rdev.stub.StartInstall(p.StartInstallRequest(package_id=pkg))
    time.sleep(1.5)  # the package is streamed completely, the script is running
    rdev.restart_agent(kill=True)
    assert wait_phase(rdev, p.PHASE_DONE_AWAITING_REBOOT, p.PHASE_FAILED) == p.PHASE_DONE_AWAITING_REBOOT
