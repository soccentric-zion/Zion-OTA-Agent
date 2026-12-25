"""End-to-end tests: the REAL zion-ota-agent binary, a fake device root and a fake swupdate.

Run: pytest test/e2e  (needs build/zion-ota-agent; set ZION_OTA_AGENT to override)
"""
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

import grpc
import pytest

REPO = Path(__file__).resolve().parents[2]
AGENT = os.environ.get("ZION_OTA_AGENT", str(REPO / "build" / "zion-ota-agent"))
MAKE_ROOT = REPO / "tools" / "make_fake_root.py"
FAKE_CLIENT = Path(__file__).with_name("fake_swupdate_client.py")


@pytest.fixture(scope="session")
def pb():
    out = Path(tempfile.mkdtemp(prefix="zo-stubs-"))
    subprocess.run([sys.executable, "-W", "ignore", "-m", "grpc_tools.protoc", f"-I{REPO/'proto'}",
                    f"--python_out={out}", f"--grpc_python_out={out}", str(REPO / "proto/zion/ota/v1/ota.proto")],
                   check=True, capture_output=True)
    for d in ("zion", "zion/ota", "zion/ota/v1"):
        (out / d / "__init__.py").touch()
    sys.path.insert(0, str(out))
    from zion.ota.v1 import ota_pb2, ota_pb2_grpc
    return ota_pb2, ota_pb2_grpc


# ---------- helpers ----------
def cpio_newc(entries):
    out = b""
    for i, (name, data) in enumerate(entries, 1):
        nm = name.encode() + b"\0"
        hdr = "070701" + "".join("%08x" % v for v in
                                 (i, 0o100644, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nm), 0))
        blob = hdr.encode() + nm
        blob += b"\0" * (-len(blob) % 4)
        blob += data
        blob += b"\0" * (-len(blob) % 4)
        out += blob
    trailer = "070701" + "".join("%08x" % v for v in (0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 11, 0)) + "TRAILER!!!\0"
    t = trailer.encode()
    t += b"\0" * (-len(t) % 4)
    return out + t


def make_swu(path, key, version="1.5.0", hw='"kv260-1.0"', sign=True):
    desc = f'software = {{ version = "{version}"; hardware-compatibility = [{hw}]; images: ( ); }};'.encode()
    entries = [("sw-description", desc)]
    if sign:
        d = path.with_suffix(".desc")
        d.write_bytes(desc)
        sig = subprocess.run(["openssl", "dgst", "-sha256", "-sign", str(key), str(d)], check=True,
                             capture_output=True).stdout
        entries.append(("sw-description.sig", sig))
    entries += [("rootfs.ext4.gz", os.urandom(3000)), ("Image", os.urandom(500))]
    path.write_bytes(cpio_newc(entries))
    return path


PROG_FMT = "<IIIQIII256s64sII2048s"


class FakeSwupdate:
    """Plays swupdate: a progress socket, a control socket (used by the fake client) and the
    on-disk effects of pre/post-install scripts inside the fake root."""

    def __init__(self, base: Path, root: Path):
        self.root = root
        self.prog_path = str(base / "prog")
        self.ctrl_path = str(base / "ctrl")
        self.mode = "ok"  # ok | fail_boot
        self.running_slot = "a"
        self.busy = False
        self.last_result = 0
        self.hold = threading.Event(); self.hold.set()       # cleared: pause while writing the rootfs
        self.conns = []
        self.listeners = []
        self.stop = False
        self.prog = socket.socket(socket.AF_UNIX); self.prog.bind(self.prog_path); self.prog.listen(4)
        self.ctrl = socket.socket(socket.AF_UNIX); self.ctrl.bind(self.ctrl_path); self.ctrl.listen(4)
        threading.Thread(target=self._accept_prog, daemon=True).start()
        threading.Thread(target=self._accept_ctrl, daemon=True).start()

    def _accept_prog(self):
        while not self.stop:
            try:
                c, _ = self.prog.accept()
            except OSError:
                return
            c.sendall(struct.pack("<I4s", 0x20000, b"ACK\0"))
            self.conns.append(c)

    def _send(self, status, step=0, nsteps=7, pct=0, hnd=b"", img=b"", info=b""):
        msg = struct.pack(PROG_FMT, 0x20000, status, 0, 0, nsteps, step, pct, img, hnd, 1, len(info), info)
        for c in self.conns:
            try:
                c.sendall(msg)
            except OSError:
                pass

    def _notify(self, status, error, level, text):
        msg = (struct.pack("<IIiii", 0x14052001, 11, status, error, level) + text.encode()).ljust(3120, b"\0")
        for c in self.listeners:
            try:
                c.sendall(msg)
            except OSError:
                pass

    def _scripts(self, step, phase):
        """swupdate runs every shellscript in every phase."""
        for name in ("pre-install.sh", "post-install.sh"):
            self._send(2, step, pct=0, hnd=b"shellscript", img=name.encode())
            self._notify(4, 0, 1, f"ERROR util.c : read_lines_notify : 1169 : {name} {phase}: harmless stderr")
            self._notify(2, 0, 4, f"[__run_cmd] : /tmp/scripts/{name} {phase}  command returned 0")
            step += 1

    def _accept_ctrl(self):
        while not self.stop:
            try:
                c, _ = self.ctrl.accept()
            except OSError:
                return
            threading.Thread(target=self._serve_ctrl, args=(c,), daemon=True).start()

    def _serve_ctrl(self, c):
        if c.recv(4, socket.MSG_PEEK) == struct.pack("<I", 0x14052001):  # ipc_message
            if c.recv(3120, socket.MSG_WAITALL)[4] == 11:  # NOTIFY_STREAM, else GET_STATUS
                c.sendall(struct.pack("<II", 0x14052001, 1).ljust(3120, b"\0"))
                self.listeners.append(c)
                return
            c.sendall(struct.pack("<IIiii", 0x14052001, 1, 2 if self.busy else 0, self.last_result, 0).ljust(3120, b"\0"))
            c.close()
            return
        self.busy = True
        try:
            self._install(c)
        finally:
            self.busy = False

    def _install(self, c):
        self.last_result = 4  # FAILURE unless it completes
        c.makefile().readline()
        boot = self.root / "boot"
        target = "b" if self.running_slot == "a" else "a"
        info = b'{"0": {"VERSION" : "1.5.0"}}'
        self._notify(1, 0, 3, "Software Update started !")
        self._send(1, info=info)
        self._scripts(1, "preinst")
        kernel = (boot / "slot-b" if target == "b" else boot) / "Image"  # each slot has its own
        kernel.parent.mkdir(exist_ok=True)
        time.sleep(0.15)
        if self.mode == "cancellable" and c.recv(1) == b"":
            self._send(4, info=info)
            return
        for pct in (0, 50, 100):
            self._send(2, 3, pct=pct, hnd=b"raw", img=b"rootfs.ext4.gz")
            time.sleep(0.1)
            self.hold.wait(30)
        self._send(2, 4, pct=0, hnd=b"rawfile", img=b"Image")
        if self.mode == "fail_boot":
            kernel.write_bytes(b"GARBAGE")  # half-written kernel
            self._notify(4, 0, 1, "ERROR raw_handler.c : install_raw_file : 255 : write error on /boot/Image")
            self._notify(4, 1, 1, "Installation failed !")
            self._scripts(4, "postfailure")
            self._send(4, info=info)  # the info of the start message, never an error
            c.sendall(b"FAIL\n"); c.close()
            return
        self._send(2, 4, pct=100, hnd=b"rawfile", img=b"Image")
        self._scripts(5, "postinst")
        # post-install.sh
        (boot / "slot_b").unlink(missing_ok=True)
        if target == "b":
            (boot / "slot_b").touch()
        (boot / "upgrade_pending").touch()
        (boot / "boot_state").write_text(f"slot={target}\ntries_remaining=3\nconfirmed=false\n")
        self.last_result = 3
        self._send(3)
        try:
            c.sendall(b"OK\n"); c.close()
        except OSError:
            pass  # the client is gone

    def close(self):
        self.stop = True
        for s in (self.prog, self.ctrl):
            s.close()


class Device:
    def __init__(self, pb, tmp, key, pub, extra=(), swupdate=FakeSwupdate, client=str(FAKE_CLIENT)):
        self.pb, self.stubs = pb
        self.base = Path(tempfile.mkdtemp(prefix="zo-"))
        self.root = self.base / "root"
        self.key = key
        subprocess.run([sys.executable, str(MAKE_ROOT), str(self.root)], check=True, capture_output=True)
        (self.root / "boot/Image").write_bytes(b"OLDKERNEL" * 10)
        (self.root / "boot/system.dtb").write_bytes(b"OLDDTB" * 10)
        shutil.copy(pub, self.root / "etc/swupdate/swupdate-public.pem")
        self.sw = swupdate(self.base, self.root)
        self.client = client
        self.sock = str(self.base / "a.sock")
        self.extra = list(extra)
        self.start()

    def start(self):
        self.proc = subprocess.Popen(
            [AGENT, "--socket", self.sock, "--root", str(self.root), "--group", "nogroup-zz",
             "--no-commands", "--swupdate-client", self.client, "--swupdate-ctrl", self.sw.ctrl_path,
             "--swupdate-progress", self.sw.prog_path, *self.extra], stderr=subprocess.DEVNULL)
        for _ in range(50):
            if os.path.exists(self.sock):
                break
            time.sleep(0.1)
        self.ch = grpc.insecure_channel("unix:" + self.sock)
        self.stub = self.stubs.OtaStub(self.ch)
        grpc.channel_ready_future(self.ch).result(10)

    def restart_agent(self, kill=False):
        self.ch.close()
        self.proc.kill() if kill else self.proc.terminate()
        self.proc.wait(5)
        Path(self.sock).unlink(missing_ok=True)
        self.start()

    def reboot_into(self, slot, state):
        subprocess.run([sys.executable, str(MAKE_ROOT), str(self.root), "--slot", slot, "--state", state],
                       check=True, capture_output=True)
        self.sw.running_slot = slot

    def upload(self, path, chunk=64 * 1024, stop_after=None, upload_id="", offset=0):
        import hashlib
        data = path.read_bytes()
        sha = hashlib.sha256(data).hexdigest()
        pb = self.pb

        def gen():
            yield pb.UploadRequest(header=pb.UploadHeader(filename=path.name, size_bytes=len(data), sha256=sha,
                                                         upload_id=upload_id, resume_offset=offset))
            sent = offset
            while sent < len(data):
                if stop_after is not None and sent >= stop_after:
                    raise RuntimeError("simulated connection drop")
                yield pb.UploadRequest(chunk=pb.UploadChunk(data=data[sent:sent + chunk]))
                sent += chunk
        return self.stub.UploadPackage(gen())

    def close(self):
        self.ch.close()
        self.proc.terminate()
        try:
            self.proc.wait(5)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            raise
        self.sw.close()
        shutil.rmtree(self.base, ignore_errors=True)


@pytest.fixture()
def keys(tmp_path):
    k = tmp_path / "priv.pem"; p = tmp_path / "pub.pem"; bad = tmp_path / "bad.pem"
    subprocess.run(["openssl", "genrsa", "-out", str(k), "2048"], check=True, capture_output=True)
    subprocess.run(["openssl", "rsa", "-in", str(k), "-pubout", "-out", str(p)], check=True, capture_output=True)
    subprocess.run(["openssl", "genrsa", "-out", str(bad), "2048"], check=True, capture_output=True)
    return k, p, bad


@pytest.fixture()
def dev(pb, tmp_path, keys):
    d = Device(pb, tmp_path, keys[0], keys[1])
    yield d
    d.close()


def code_of(e):  # "[1001] text" -> 1001
    m = re.match(r"\[(\d+)\]", e.details() or "")
    return int(m.group(1)) if m else None


def run_install(dev, pkg_id, **kw):
    pb = dev.pb
    r = dev.stub.StartInstall(pb.StartInstallRequest(package_id=pkg_id, **kw))
    return r, list(dev.stub.WatchInstall(pb.WatchInstallRequest(install_id=r.install_id)))


# ---------- tests ----------
def test_info_and_layout(dev):
    pb = dev.pb
    i = dev.stub.GetInfo(pb.GetInfoRequest())
    assert i.api_version == 1 and i.board.startswith("Xilinx Kria") and i.os_version == "1.4.0"
    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_a.running and not l.slot_b.running
    assert l.recommended_target == pb.SLOT_B
    assert l.slot_b.partition.size_bytes == 2048 * 1024 * 1024


def test_upload_resume_inspect(dev, tmp_path, keys):
    pb = dev.pb
    swu = make_swu(tmp_path / "ok.swu", keys[0])
    with pytest.raises(Exception):
        dev.upload(swu, chunk=1024, stop_after=2048)            # connection "drops" mid-upload
    # find the partial upload on the device and resume from where it stopped
    staging = dev.root / "home/zion-ota/staging"
    part = next(staging.glob("*.part"))
    upload_id = part.stem
    st = dev.stub.GetUploadStatus(pb.UploadStatusRequest(upload_id=upload_id))
    assert st.exists and not st.complete and st.received_bytes > 0
    r = dev.upload(swu, chunk=1024, upload_id=upload_id, offset=st.received_bytes)
    assert r.package_id == upload_id and r.sha256_ok
    ins = dev.stub.InspectPackage(pb.InspectRequest(package_id=r.package_id))
    assert ins.signature_valid and ins.compatible and ins.package_version == "1.5.0"
    assert "rootfs.ext4.gz" in list(ins.images)


def test_upload_rejects_bad_checksum(dev, tmp_path, keys):
    pb = dev.pb
    swu = make_swu(tmp_path / "ok.swu", keys[0])
    data = swu.read_bytes()

    def gen():
        yield pb.UploadRequest(header=pb.UploadHeader(filename="x", size_bytes=len(data), sha256="0" * 64))
        yield pb.UploadRequest(chunk=pb.UploadChunk(data=data))
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.UploadPackage(gen())
    assert code_of(e.value) == 1010


@pytest.mark.parametrize("kw,code", [
    ({"sign": False}, 1001),
    ({"hw": '"kr260-1.0"'}, 1002),
    ({"version": "1.0.0"}, 1003),
])
def test_start_refused_before_any_write(dev, tmp_path, keys, kw, code):
    pb = dev.pb
    swu = make_swu(tmp_path / "p.swu", keys[0], **kw)
    r = dev.upload(swu)
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    assert code_of(e.value) == code
    assert not (dev.root / "boot/upgrade_pending").exists()


def test_wrong_key_signature_refused(dev, tmp_path, keys):
    swu = make_swu(tmp_path / "p.swu", keys[2])  # signed with a different key
    r = dev.upload(swu)
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(dev.pb.StartInstallRequest(package_id=r.package_id))
    assert code_of(e.value) == 1001


def test_full_install_then_confirm(dev, tmp_path, keys):
    pb = dev.pb
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    start, events = run_install(dev, r.package_id, expected_running_version="1.4.0")
    assert start.target == pb.SLOT_B
    phases = [e.phase for e in events]
    assert phases[-1] == pb.PHASE_DONE_AWAITING_REBOOT, [(e.phase, e.error, e.log_line) for e in events]
    for p in (pb.PHASE_PREPARING, pb.PHASE_WRITING_ROOTFS, pb.PHASE_WRITING_BOOT, pb.PHASE_FINALIZING):
        assert p in phases
    assert [e.percent for e in events] == sorted(e.percent for e in events)
    assert events[-1].percent == 100
    seqs = [e.sequence for e in events]
    assert seqs == sorted(seqs) and len(set(seqs)) == len(seqs)
    # resume the event stream from the middle
    tail = list(dev.stub.WatchInstall(pb.WatchInstallRequest(from_sequence=seqs[len(seqs) // 2])))
    assert tail and tail[-1].phase == pb.PHASE_DONE_AWAITING_REBOOT

    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_a.running and l.slot_b.next_boot and l.boot_state.upgrade_pending
    assert l.slot_b.health == pb.SLOT_HEALTH_PENDING_BOOT
    assert l.install_phase == pb.PHASE_DONE_AWAITING_REBOOT
    assert dev.stub.Reboot(pb.RebootRequest()).scheduled

    # --- the device reboots into slot B, on trial ---
    dev.reboot_into("b", "trial")
    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_b.running and l.slot_b.health == pb.SLOT_HEALTH_TRIAL
    assert l.recommended_target == pb.SLOT_UNSPECIFIED          # blocked while on trial
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.ConfirmSlot(pb.ConfirmSlotRequest(slot=pb.SLOT_A))
    assert code_of(e.value) == 1012
    # a failing health check blocks confirmation unless forced
    (dev.root / "run/zion").mkdir(parents=True, exist_ok=True)
    (dev.root / "run/zion/health").write_text("FAIL: zion-client inactive\n")
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.ConfirmSlot(pb.ConfirmSlotRequest(slot=pb.SLOT_B))
    assert code_of(e.value) == 1013
    assert dev.stub.ConfirmSlot(pb.ConfirmSlotRequest(slot=pb.SLOT_B, force=True)).confirmed
    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_b.health == pb.SLOT_HEALTH_CONFIRMED
    assert (dev.root / "boot/boot_ok").exists()
    assert l.recommended_target == pb.SLOT_A


def test_failed_write_keeps_old_slot(dev, tmp_path, keys):
    pb = dev.pb
    dev.sw.mode = "fail_boot"
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    start, events = run_install(dev, r.package_id)
    assert events[-1].phase == pb.PHASE_FAILED and events[-1].error_code == 1009
    assert events[-1].error == "swupdate could not install the package: write error on /boot/Image"
    boot = dev.root / "boot"
    assert (boot / "Image").read_bytes() == b"OLDKERNEL" * 10      # the running slot's kernel
    assert not (boot / "upgrade_pending").exists() and not (boot / "slot_b").exists()
    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_a.running and l.slot_a.next_boot and l.recommended_target == pb.SLOT_B
    with pytest.raises(grpc.RpcError) as e:                        # nothing to reboot into
        dev.stub.Reboot(pb.RebootRequest())
    assert code_of(e.value) == 1011


def test_target_running_slot_refused(dev, tmp_path, keys):
    pb = dev.pb
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id, target=pb.SLOT_A))
    assert code_of(e.value) == 1006
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id, expected_running_version="0.0.1"))
    assert code_of(e.value) == 1008


def test_rollback_from_trial(dev):
    pb = dev.pb
    dev.reboot_into("b", "trial")
    r = dev.stub.Rollback(pb.RollbackRequest())
    assert r.scheduled
    boot = dev.root / "boot"
    assert not (boot / "slot_b").exists() and not (boot / "upgrade_pending").exists()
    assert (boot / "Image").read_bytes() == b"OLDKERNEL" * 10
    with pytest.raises(grpc.RpcError) as e:                        # nothing left to roll back
        dev.stub.Rollback(pb.RollbackRequest())
    assert code_of(e.value) == 1011


def wait_phase(dev, *phases, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        p = dev.stub.GetLayout(dev.pb.GetLayoutRequest()).install_phase
        if p in phases:
            return p
        time.sleep(0.05)
    raise AssertionError(f"phase is {p}, wanted {phases}")


def test_package_is_removed_after_install(dev, tmp_path, keys):
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    run_install(dev, r.package_id)
    assert list((dev.root / "home/zion-ota/staging").iterdir()) == []


def test_agent_killed_during_install_that_succeeds(dev, tmp_path, keys):
    pb = dev.pb
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    dev.sw.hold.clear()
    start = dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    wait_phase(dev, pb.PHASE_WRITING_ROOTFS)
    dev.restart_agent(kill=True)
    with pytest.raises(grpc.RpcError) as e:       # swupdate is still writing: nothing else may start
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    assert code_of(e.value) == 1007
    assert not dev.stub.CancelInstall(pb.CancelInstallRequest()).cancelled
    dev.sw.hold.set()
    ev = list(dev.stub.WatchInstall(pb.WatchInstallRequest(install_id=start.install_id)))
    assert ev[-1].phase == pb.PHASE_DONE_AWAITING_REBOOT
    dev.restart_agent()                           # the finished install survives another restart
    assert dev.stub.Reboot(pb.RebootRequest()).scheduled


def test_agent_stopped_during_install_that_fails(dev, tmp_path, keys):
    pb = dev.pb
    dev.sw.mode = "fail_boot"
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    dev.sw.hold.clear()
    dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    wait_phase(dev, pb.PHASE_WRITING_ROOTFS)
    dev.restart_agent()
    dev.sw.hold.set()
    wait_phase(dev, pb.PHASE_FAILED)
    assert (dev.root / "boot/Image").read_bytes() == b"OLDKERNEL" * 10
    dev.sw.mode = "ok"                            # the package is still there: try again
    _, ev = run_install(dev, r.package_id)
    assert ev[-1].phase == pb.PHASE_DONE_AWAITING_REBOOT


def test_cancel_stops_the_client(dev, tmp_path, keys):
    pb = dev.pb
    dev.sw.mode = "cancellable"                   # goes on only when the client is gone
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    start = dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    wait_phase(dev, pb.PHASE_PREPARING)
    assert dev.stub.CancelInstall(pb.CancelInstallRequest(install_id=start.install_id)).cancelled
    ev = list(dev.stub.WatchInstall(pb.WatchInstallRequest(install_id=start.install_id), timeout=15))
    assert ev[-1].phase == pb.PHASE_CANCELLED


def test_rollback_of_a_pending_update_allows_a_new_install(dev, tmp_path, keys):
    pb = dev.pb
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    run_install(dev, r.package_id)
    assert not dev.stub.Rollback(pb.RollbackRequest()).scheduled
    l = dev.stub.GetLayout(pb.GetLayoutRequest())
    assert l.slot_a.next_boot and l.recommended_target == pb.SLOT_B and l.install_phase == pb.PHASE_IDLE
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.Reboot(pb.RebootRequest())
    assert code_of(e.value) == 1011
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    _, ev = run_install(dev, r.package_id)
    assert ev[-1].phase == pb.PHASE_DONE_AWAITING_REBOOT


def test_unknown_hardware_or_version_is_refused(dev, tmp_path, keys):
    pb = dev.pb
    r = dev.upload(make_swu(tmp_path / "ok.swu", keys[0], version=""))
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id))
    assert code_of(e.value) == 1003
    (dev.root / "etc/swupdate/swupdate.cfg").write_text("")
    (dev.root / "etc/hwrevision").unlink()
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(pb.StartInstallRequest(package_id=r.package_id, allow_downgrade=True))
    assert code_of(e.value) == 1002


def header_only(pb, stub, uid, size=100, go=None, chunk=b""):
    """An upload that sends a header (and maybe a chunk) and then stays open until `go` is set."""
    def gen():
        yield pb.UploadRequest(header=pb.UploadHeader(filename="x", size_bytes=size, upload_id=uid))
        if chunk:
            yield pb.UploadRequest(chunk=pb.UploadChunk(data=chunk))
        go.wait(20)
    return stub.UploadPackage.future(gen())


def wait_part(dev, uid, size):
    part = dev.root / "home/zion-ota/staging" / f"{uid}.part"
    for _ in range(100):
        if part.exists() and part.stat().st_size == size:
            return part
        time.sleep(0.05)
    raise AssertionError("no partial upload")


def test_second_client_cannot_disturb_an_upload(dev, tmp_path, keys):
    pb, go = dev.pb, threading.Event()
    first = header_only(pb, dev.stub, "a" * 32, go=go, chunk=b"12345")
    part = wait_part(dev, "a" * 32, 5)
    with pytest.raises(grpc.RpcError) as e:
        dev.upload(make_swu(tmp_path / "ok.swu", keys[0]))
    assert code_of(e.value) == 1007 and part.exists()
    assert not first.done()
    go.set()


def test_reconnecting_client_takes_over_its_stale_stream(dev, tmp_path, keys):
    pb, go = dev.pb, threading.Event()
    swu = make_swu(tmp_path / "ok.swu", keys[0])
    old = header_only(pb, dev.stub, "b" * 32, size=swu.stat().st_size, go=go, chunk=swu.read_bytes()[:1000])
    wait_part(dev, "b" * 32, 1000)
    assert dev.upload(swu, upload_id="b" * 32, offset=1000).sha256_ok
    assert old.exception(10) is not None
    go.set()


def test_full_disk_during_upload(dev, tmp_path, keys):
    part = dev.root / "home/zion-ota/staging" / ("c" * 32 + ".part")
    part.symlink_to("/dev/full")
    with pytest.raises(grpc.RpcError) as e:
        dev.upload(make_swu(tmp_path / "ok.swu", keys[0]), upload_id="c" * 32)
    assert code_of(e.value) == 1004
    assert not part.is_symlink()


def test_truncated_package_is_refused(dev, tmp_path, keys):
    swu = make_swu(tmp_path / "ok.swu", keys[0])
    swu.write_bytes(swu.read_bytes()[:-1200])
    r = dev.upload(swu)
    with pytest.raises(grpc.RpcError) as e:
        dev.stub.StartInstall(dev.pb.StartInstallRequest(package_id=r.package_id))
    assert code_of(e.value) == 1001


def test_malformed_ids_and_hashes_are_refused(dev):
    pb = dev.pb
    for kw in ({"upload_id": "../../../boot/Image"}, {"sha256": "zz"}):
        with pytest.raises(grpc.RpcError) as e:
            dev.stub.UploadPackage(iter([pb.UploadRequest(header=pb.UploadHeader(size_bytes=1, **kw))]))
        assert code_of(e.value) == 1014


def test_automatic_confirmation(pb, tmp_path, keys):
    uptime = time.clock_gettime(time.CLOCK_BOOTTIME)
    d = Device(pb, tmp_path, keys[0], keys[1], extra=["--auto-confirm", "--auto-confirm-times", f"2,2,{uptime + 60}"])
    try:
        for verdict, health in (("PASS", d.pb.SLOT_HEALTH_CONFIRMED), ("FAIL", d.pb.SLOT_HEALTH_FAILED)):
            d.reboot_into("b", "trial")
            d.restart_agent()
            (d.root / "run/zion").mkdir(parents=True)
            (d.root / "run/zion/health").write_text(verdict + ": x\n")
            assert d.stub.GetLayout(d.pb.GetLayoutRequest()).slot_b.health == d.pb.SLOT_HEALTH_TRIAL
            time.sleep(4.5)
            assert d.stub.GetLayout(d.pb.GetLayoutRequest()).slot_b.health == health
    finally:
        d.close()


def test_waiting_slot_shows_the_package_version(dev, tmp_path, keys):
    p = dev.pb
    layout = lambda: dev.stub.GetLayout(p.GetLayoutRequest())  # noqa: E731
    assert layout().slot_b.os_version == ""
    _, ev = run_install(dev, dev.upload(make_swu(tmp_path / "v.swu", keys[0], version="1.5.0")).package_id)
    assert ev[-1].phase == p.PHASE_DONE_AWAITING_REBOOT
    assert (layout().slot_a.os_version, layout().slot_b.os_version) == ("1.4.0", "1.5.0")
    dev.restart_agent(kill=True)
    assert (layout().slot_a.os_version, layout().slot_b.os_version) == ("1.4.0", "1.5.0")
    dev.stub.Rollback(p.RollbackRequest())  # cancelled: what is in the slot will not be started
    assert layout().slot_b.os_version == ""
