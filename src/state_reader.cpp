#include "state_reader.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

#include "boot_files.h"

namespace zion::ota {
namespace {

constexpr uint32_t kApiVersion = 1;
constexpr const char* kLabelBoot = "boot";
constexpr const char* kLabelSlotA = "rootfs-a";
constexpr const char* kLabelSlotB = "rootfs-b";
constexpr const char* kLabelPst = "pst";
constexpr const char* kLabelHome = "home";

std::string StripNul(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\0'), s.end());
  return s;
}

}  // namespace

std::string Trim(std::string s) {
  const char* ws = " \t\r\n";
  auto b = s.find_first_not_of(ws);
  if (b == std::string::npos) return "";
  auto e = s.find_last_not_of(ws);
  return s.substr(b, e - b + 1);
}

std::string OsReleaseValue(const std::string& text, const std::string& key) {
  std::istringstream in(text);
  std::string line;
  const std::string prefix = key + "=";
  while (std::getline(in, line)) {
    if (line.compare(0, prefix.size(), prefix) != 0) continue;
    std::string v = Trim(line.substr(prefix.size()));
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
      v = v.substr(1, v.size() - 2);
    return v;
  }
  return "";
}

v1::GetInfoResponse StateReader::Info() const {
  v1::GetInfoResponse r;
  r.set_agent_version(agent_version_);
  r.set_api_version(kApiVersion);
  auto rd = [&](const char* path) { return probe_->ReadFile(path).value_or(""); };

  r.set_hostname(Trim(rd("/etc/hostname")));
  const std::string osr = rd("/etc/os-release");
  r.set_os_name(OsReleaseValue(osr, "PRETTY_NAME").empty() ? OsReleaseValue(osr, "NAME")
                                                          : OsReleaseValue(osr, "PRETTY_NAME"));
  r.set_os_version(OsReleaseValue(osr, "VERSION_ID").empty() ? OsReleaseValue(osr, "VERSION")
                                                            : OsReleaseValue(osr, "VERSION_ID"));
  std::string board = Trim(StripNul(rd("/proc/device-tree/model")));
  r.set_board(board);

  // swupdate matches packages against /etc/hwrevision ("<board> <revision>"); identify in
  // swupdate.cfg is only the fallback.
  {
    std::istringstream hw(rd("/etc/hwrevision"));
    std::string name, rev;
    if (hw >> name >> rev) r.set_hardware_revision(rev);
  }
  if (r.hardware_revision().empty()) {
    const std::string cfg = rd("/etc/swupdate/swupdate.cfg");
    auto pos = cfg.find("hardware-revision");
    if (pos != std::string::npos) {
      auto q1 = cfg.find('"', pos);
      auto q2 = q1 == std::string::npos ? q1 : cfg.find('"', q1 + 1);
      if (q2 != std::string::npos) r.set_hardware_revision(cfg.substr(q1 + 1, q2 - q1 - 1));
    }
  }
  r.set_kernel(Trim(rd("/proc/sys/kernel/osrelease")));
  r.set_machine_id(Trim(rd("/etc/machine-id")));
  r.set_uptime_seconds(static_cast<uint64_t>(std::strtod(rd("/proc/uptime").c_str(), nullptr)));
  return r;
}

uint64_t StateReader::StagingFreeBytes() const {
  auto u = probe_->Usage("/home");
  return u ? u->avail : 0;
}

v1::Partition StateReader::PartitionByLabel(const std::string& label) const {
  v1::Partition p;
  p.set_label(label);
  const std::string dev = probe_->LabelDevice(label);
  if (dev.empty()) return p;
  p.set_device(dev);
  p.set_size_bytes(probe_->BlockSizeBytes(dev));
  if (auto m = probe_->MountFor(dev)) {
    p.set_mountpoint(m->mountpoint);
    p.set_fstype(m->fstype);
    if (auto u = probe_->Usage(m->mountpoint)) {
      p.set_used_bytes(u->used);
      if (p.size_bytes() == 0) p.set_size_bytes(u->total);
    }
  }
  return p;
}

namespace {

// Health of `slot` from the boot markers. boot_state names the slot it describes, so an update that
// waits for its first boot, or that U-Boot already rolled back, is not mistaken for a trial of the
// running slot.
v1::SlotHealth Health(v1::Slot slot, v1::Slot running, v1::Slot next_boot, bool upgrade_pending,
                      const std::optional<BootStateFile>& st) {
  if (slot != running) {
    if (slot == next_boot && upgrade_pending) return v1::SLOT_HEALTH_PENDING_BOOT;
    if (st && st->failed_slot == slot) return v1::SLOT_HEALTH_FAILED;
    if (st && !st->confirmed && st->slot == slot && !upgrade_pending) return v1::SLOT_HEALTH_FAILED;
    return v1::SLOT_HEALTH_UNKNOWN;
  }
  if (!st) return upgrade_pending && next_boot == slot ? v1::SLOT_HEALTH_TRIAL : v1::SLOT_HEALTH_CONFIRMED;
  if (st->failed_slot == slot) return v1::SLOT_HEALTH_FAILED;  // rolled back, restart outstanding
  if (st->slot == slot) return st->confirmed ? v1::SLOT_HEALTH_CONFIRMED : v1::SLOT_HEALTH_TRIAL;
  if (st->slot == v1::SLOT_UNSPECIFIED)
    return next_boot == slot && !st->confirmed ? v1::SLOT_HEALTH_TRIAL : v1::SLOT_HEALTH_CONFIRMED;
  // The state is about the other slot. "Other slot confirmed" while this one was selected and booted
  // means nobody ever judged this one: post-install was cut off half way.
  return st->confirmed && next_boot == slot ? v1::SLOT_HEALTH_TRIAL : v1::SLOT_HEALTH_CONFIRMED;
}

}  // namespace

v1::GetLayoutResponse StateReader::Layout() const {
  v1::GetLayoutResponse r;

  // Running slot: compare the root device against each slot label's device.
  const std::string root_dev = probe_->RootDevice();
  v1::Slot running = v1::SLOT_UNSPECIFIED;
  if (!root_dev.empty()) {
    if (root_dev == probe_->LabelDevice(kLabelSlotA)) running = v1::SLOT_A;
    else if (root_dev == probe_->LabelDevice(kLabelSlotB)) running = v1::SLOT_B;
  }

  // Bootloader markers on the FAT /boot partition.
  const v1::Slot next_boot = probe_->Exists("/boot/slot_b") ? v1::SLOT_B : v1::SLOT_A;
  const bool upgrade_pending = probe_->Exists("/boot/upgrade_pending");
  std::optional<BootStateFile> st;
  if (auto text = probe_->ReadFile(kBootStatePath)) st = BootStateFile::Parse(*text);
  v1::BootState& bs = *r.mutable_boot_state();
  bs.set_upgrade_pending(upgrade_pending);
  bs.set_confirmed(!st || st->confirmed);
  if (st) bs.set_tries_remaining(st->tries_remaining);

  const std::string osr = probe_->ReadFile("/etc/os-release").value_or("");
  std::string ver = OsReleaseValue(osr, "VERSION_ID");
  if (ver.empty()) ver = OsReleaseValue(osr, "VERSION");

  std::optional<InstallJournal> journal;
  if (auto text = probe_->ReadFile(kJournalPath)) journal = InstallJournal::Parse(*text);

  auto slot = [&](v1::SlotInfo* s, v1::Slot which, const char* label) {
    s->set_slot(which);
    *s->mutable_partition() = PartitionByLabel(label);
    s->set_running(which == running);
    s->set_next_boot(which == next_boot);
    s->set_health(Health(which, running, next_boot, upgrade_pending, st));
    // Only the running slot's version is readable without mounting the other rootfs. For a slot that
    // waits for its first boot it is the version of the package we installed there.
    if (which == running) s->set_os_version(ver);
    else if (s->health() == v1::SLOT_HEALTH_PENDING_BOOT && journal && journal->target == which)
      s->set_os_version(journal->version);
  };
  slot(r.mutable_slot_a(), v1::SLOT_A, kLabelSlotA);
  slot(r.mutable_slot_b(), v1::SLOT_B, kLabelSlotB);
  *r.mutable_boot() = PartitionByLabel(kLabelBoot);
  *r.mutable_pst() = PartitionByLabel(kLabelPst);
  *r.mutable_home() = PartitionByLabel(kLabelHome);

  // Where an install may go.
  const auto& running_info = running == v1::SLOT_A ? r.slot_a() : r.slot_b();
  if (running == v1::SLOT_UNSPECIFIED) {
    r.set_target_blocked_reason("running slot could not be determined");
  } else if (running_info.health() == v1::SLOT_HEALTH_TRIAL) {
    r.set_target_blocked_reason("running slot is in trial: confirm or roll back first");
  } else if (!running_info.next_boot()) {
    r.set_target_blocked_reason(upgrade_pending ? "an installed update is waiting for a reboot"
                                                : "a rollback is waiting for a reboot");
  } else {
    r.set_recommended_target(running == v1::SLOT_A ? v1::SLOT_B : v1::SLOT_A);
  }

  if (auto u = probe_->Usage("/home")) r.set_staging_free_bytes(u->avail);
  r.set_install_phase(v1::PHASE_IDLE);
  return r;
}

}  // namespace zion::ota
