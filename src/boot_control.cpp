#include "boot_control.h"

#include <sys/mount.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#include "util/file.h"
#include "util/proc.h"
#include "util/sha256.h"

namespace zion::ota {
namespace {

// Slot A boots these from /boot, slot B from /boot/slot-b. Packages from before per-slot kernels
// overwrite the pair in /boot for either slot, after pre-install.sh has saved it as *.prev.
constexpr const char* kKernelFiles[] = {"Image", "system.dtb"};

const v1::SlotInfo* Running(const v1::GetLayoutResponse& l) {
  return l.slot_a().running() ? &l.slot_a() : l.slot_b().running() ? &l.slot_b() : nullptr;
}

bool Exists(const std::string& p) { return ::access(p.c_str(), F_OK) == 0; }

}  // namespace

// The system call instead of mount(8), which would look up LABEL=boot from fstab and for that open
// block devices, which the unit's sandbox does not allow.
void BootControl::RemountBoot(bool rw) {
  if (!run_) return;
  struct statvfs vfs;
  unsigned long flags = MS_REMOUNT | (rw ? 0 : MS_RDONLY);
  if (::statvfs("/boot", &vfs) == 0) {
    if (vfs.f_flag & ST_NOSUID) flags |= MS_NOSUID;
    if (vfs.f_flag & ST_NODEV) flags |= MS_NODEV;
    if (vfs.f_flag & ST_NOEXEC) flags |= MS_NOEXEC;
    if (vfs.f_flag & ST_NOATIME) flags |= MS_NOATIME;
  }
  if (::mount(nullptr, "/boot", nullptr, flags, nullptr) != 0)
    std::cerr << "zion-ota-agent: cannot remount /boot " << (rw ? "rw" : "ro") << ": " << std::strerror(errno) << "\n";
}

bool BootControl::SetEnv(const char* name, const char* value) {
  if (!run_ || RunCommand({"fw_setenv", name, value}) == 0) return true;
  std::cerr << "zion-ota-agent: fw_setenv " << name << " failed (boot_ok resets it on the next boot)\n";
  return false;
}

std::optional<InstallJournal> BootControl::Journal() const {
  return InstallJournal::Parse(ReadFileOrEmpty(Path(kJournalPath)));
}

std::optional<BootStateFile> BootControl::StateFile() const {
  if (!Exists(Path(kBootStatePath))) return std::nullopt;
  return BootStateFile::Parse(ReadFileOrEmpty(Path(kBootStatePath)));
}

std::string BootControl::BootId() const {
  std::string id = ReadFileOrEmpty(Path("/proc/sys/kernel/random/boot_id"));
  while (!id.empty() && id.back() == '\n') id.pop_back();
  return id;
}

grpc::Status BootControl::Confirm(const v1::GetLayoutResponse& l, v1::Slot slot, bool force,
                                  std::string* detail) {
  const v1::SlotInfo* running = Running(l);
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kConfirmWrongSlot, "running slot unknown");
  if (slot != running->slot())
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kConfirmWrongSlot, "only the running slot can be confirmed");
  if (running->health() == v1::SLOT_HEALTH_CONFIRMED) {
    *detail = "slot is already confirmed";
    return grpc::Status::OK;
  }
  const auto st = StateFile();
  if (running->health() != v1::SLOT_HEALTH_TRIAL || (st && st->rollback))
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kStateChanged, "this slot is being rolled back");
  if (!force && ReadFileOrEmpty(Path("/run/zion/health")).compare(0, 4, "FAIL") == 0)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kHealthCheckFailing,
                "the device health check reports FAIL; fix it or confirm with force");

  RemountBoot(true);
  // Disarm U-Boot's boot counter first. If power fails before the next step the slot is simply still
  // on trial; the other order could leave a confirmed slot that U-Boot counts down and rolls back.
  bool ok = RemoveFile(Path(kUpgradePending)) && SyncDirOf(Path(kUpgradePending));
  BootStateFile good;
  good.slot = running->slot();
  good.tries_remaining = 3;
  good.confirmed = true;
  ok = ok && WriteFileAtomic(Path(kBootStatePath), good.Format());
  if (ok) {
    if (!WriteFileAtomic(Path(kBootOk), ""))  // makes boot.cmd.zion reset its counter
      std::cerr << "zion-ota-agent: cannot write boot_ok\n";
    ForgetInstall();
    ::sync();
  }
  RemountBoot(false);
  if (!ok) return grpc::Status(grpc::StatusCode::INTERNAL, "cannot write the boot state; the slot is still on trial");
  SetEnv("upgrade_available", "0");
  SetEnv("bootcount", "0");
  *detail = "slot confirmed";
  return grpc::Status::OK;
}

void BootControl::ForgetInstall() {
  bool ok = RemoveFile(Path(kJournalPath)) && RemoveFile(Path(kRollbackB));
  for (const char* f : kKernelFiles)
    for (const char* ext : {".prev", ".tmp"}) ok = RemoveFile(Path(std::string("/boot/") + f + ext)) && ok;
  SyncDirOf(Path(kJournalPath));
  if (!ok) std::cerr << "zion-ota-agent: cannot remove install leftovers from /boot\n";
}

// Makes sure the slot we return to has the kernel and DTB it had before the install. With a journal the content is checked against the hashes taken
// before the install, so a half-written backup is never used. The backups stay in place.
bool BootControl::RestoreKernel(std::string* detail) {
  std::map<std::string, std::string> want;  // file -> hash, "" = unknown
  if (const auto journal = Journal()) {
    want = journal->sha256;
  } else {
    for (const char* f : kKernelFiles)
      if (Exists(Path(std::string("/boot/") + f + ".prev"))) want[f] = "";
  }
  bool ok = true;
  for (const auto& [f, hash] : want) {
    const std::string cur = Path("/boot/" + f), prev = cur + ".prev";
    if (!hash.empty()) {
      if (Sha256File(cur) == hash) continue;
      if (Sha256File(prev) != hash) {
        ok = false;
        *detail += "no intact backup of /boot/" + f + "; ";
        continue;
      }
    }
    if (!CopyFileAtomic(prev, cur)) {
      ok = false;
      *detail += "cannot restore /boot/" + f + "; ";
    }
  }
  if (!ok) std::cerr << "zion-ota-agent: ERROR: " << *detail << "\n";
  return ok;
}

bool BootControl::Revert(v1::Slot back, v1::Slot failed, std::string* detail) {
  RemountBoot(true);
  const auto st = StateFile();
  const bool b_selected = Exists(Path(kSlotBMarker));
  bool ok = true;
  if (b_selected != (back == v1::SLOT_B) || Exists(Path(kUpgradePending)) || (st && !st->confirmed)) {
    // Record the decision. After a power cut boot-watchdog.sh sees no tries left and finishes the
    // rollback itself, and nothing confirms the slot meanwhile.
    BootStateFile undo;
    undo.slot = OtherSlot(back);
    undo.rollback = true;
    ok = WriteFileAtomic(Path(kBootStatePath), undo.Format());
  }
  // The kernel may be shared, so it goes back before the old slot is selected. A kernel that cannot be
  // restored is reported but does not keep us on the bad slot.
  if (ok) RestoreKernel(detail);
  if (ok) {
    SetEnv("bootcount", "0");
    ok = back == v1::SLOT_B ? WriteFileAtomic(Path(kSlotBMarker), "") : RemoveFile(Path(kSlotBMarker));
    ok = ok && RemoveFile(Path(kUpgradePending)) && RemoveFile(Path(kBootOk)) && SyncDirOf(Path(kUpgradePending));
  }
  if (ok) {
    BootStateFile good;
    good.slot = back;
    good.tries_remaining = 3;
    good.confirmed = true;
    good.failed_slot = failed;
    ok = WriteFileAtomic(Path(kBootStatePath), good.Format());
  }
  if (ok) ForgetInstall();
  ::sync();
  RemountBoot(false);
  if (ok) SetEnv("upgrade_available", "0");
  else *detail += "cannot write the boot state";
  return ok;
}

grpc::Status BootControl::Rollback(const v1::GetLayoutResponse& l, std::string* detail, bool* reboot) {
  const v1::SlotInfo* running = Running(l);
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kNotReadyToReboot, "running slot unknown");
  const bool trial = running->health() == v1::SLOT_HEALTH_TRIAL;
  const bool pending = !running->next_boot() && l.boot_state().upgrade_pending();
  if (!trial && !pending)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kNotReadyToReboot, "nothing to roll back");

  // Slot to return to: the other one if we are running the trial slot, else the running one.
  std::string problem;
  const bool ok = trial ? Revert(OtherSlot(running->slot()), running->slot(), &problem)
                        : Revert(running->slot(), v1::SLOT_UNSPECIFIED, &problem);
  if (!ok) return grpc::Status(grpc::StatusCode::INTERNAL, "rollback failed: " + problem);
  *reboot = trial;
  *detail = trial ? "rolled back; reboot required" : "pending update cancelled";
  if (!problem.empty()) *detail += " (" + problem + ")";
  return grpc::Status::OK;
}

grpc::Status BootControl::BeginInstall(InstallJournal j) {
  const bool own_kernel = j.target == v1::SLOT_A && Exists(Path("/boot/slot-b/Image"));
  for (const char* f : kKernelFiles) {
    const std::string name = std::string(own_kernel ? "slot-b/" : "") + f;
    const std::string h = Sha256File(Path("/boot/" + name));
    if (!h.empty()) j.sha256[name] = h;
  }
  j.boot_id = BootId();
  RemountBoot(true);
  // A leftover boot_ok would make U-Boot drop upgrade_pending on the first boot of the new slot and
  // so disable its rollback counter.
  bool ok = RemoveFile(Path(kBootOk));
  ForgetInstall();
  ok = ok && WriteFileAtomic(Path(kJournalPath), j.Format());
  RemountBoot(false);
  return ok ? grpc::Status::OK : grpc::Status(grpc::StatusCode::INTERNAL, "cannot write to /boot; install not started");
}

bool BootControl::MarkInstalled() {
  auto j = Journal();
  if (!j) return false;
  j->installed = true;
  RemountBoot(true);
  bool ok = RemoveFile(Path(kBootOk)) && WriteFileAtomic(Path(kJournalPath), j->Format());
  ::sync();
  RemountBoot(false);
  return ok;
}

bool BootControl::ArmTrial(v1::Slot slot) {
  BootStateFile st;
  st.slot = slot;
  st.tries_remaining = 3;
  RemountBoot(true);
  const bool ok = WriteFileAtomic(Path(kBootStatePath), st.Format()) &&
                  (slot == v1::SLOT_A ? WriteFileAtomic(Path(kRollbackB), "") : RemoveFile(Path(kRollbackB))) &&
                  WriteFileAtomic(Path(kUpgradePending), "");
  RemountBoot(false);
  return ok;
}

void BootControl::Reboot(unsigned delay) {
  if (!reboot_hook_ && !run_) return;
  // Copies, so the thread does not depend on this object.
  std::thread([hook = reboot_hook_, delay] {
    std::this_thread::sleep_for(std::chrono::seconds(delay));
    ::sync();
    if (hook) { hook(delay); return; }
    for (;;) {  // a rollback is only complete after the restart, so keep asking
      if (RunCommand({"/sbin/reboot"}) != 0) std::cerr << "zion-ota-agent: reboot command failed\n";
      std::this_thread::sleep_for(std::chrono::seconds(60));
    }
  }).detach();
}

}  // namespace zion::ota
