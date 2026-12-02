#include "state_reader.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace zion::ota {
namespace {

constexpr uint32_t kApiVersion = 1;
constexpr const char* kLabelBoot = "boot";
constexpr const char* kLabelSlotA = "rootfs-a";
constexpr const char* kLabelSlotB = "rootfs-b";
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

  // swupdate.cfg: identify: { hardware-revision = "1.0"; }
  {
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

v1::SlotInfo StateReader::BuildSlot(v1::Slot slot, const std::string& label, v1::Slot running,
                                    v1::Slot next_boot, const v1::BootState& bs,
                                    bool has_state_file, bool upgrade_pending,
                                    const std::string& running_version) const {
  v1::SlotInfo s;
  s.set_slot(slot);
  *s.mutable_partition() = PartitionByLabel(label);
  const bool is_running = slot == running;
  s.set_running(is_running);
  s.set_next_boot(slot == next_boot);
  if (is_running) {
    // Only the running slot's version is readable without mounting the other rootfs.
    s.set_os_version(running_version);
    const bool on_trial = (upgrade_pending || has_state_file) && !bs.confirmed();
    s.set_health(on_trial ? v1::SLOT_HEALTH_TRIAL : v1::SLOT_HEALTH_CONFIRMED);
  } else if (slot == next_boot && upgrade_pending) {
    s.set_health(v1::SLOT_HEALTH_PENDING_BOOT);
  } else {
    s.set_health(v1::SLOT_HEALTH_UNKNOWN);
  }
  return s;
}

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
  v1::BootState bs;
  bs.set_upgrade_pending(upgrade_pending);
  bs.set_confirmed(true);
  bool has_state_file = false;
  if (auto st = probe_->ReadFile("/boot/boot_state")) {
    has_state_file = true;
    bs.set_confirmed(false);
    std::istringstream in(*st);
    std::string line;
    while (std::getline(in, line)) {
      line = Trim(line);
      if (line.empty() || line[0] == '#') continue;
      auto eq = line.find('=');
      if (eq == std::string::npos) continue;
      const std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
      if (k == "tries_remaining") bs.set_tries_remaining(static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10)));
      else if (k == "confirmed") bs.set_confirmed(v == "true");
    }
  }
  *r.mutable_boot_state() = bs;

  const std::string osr = probe_->ReadFile("/etc/os-release").value_or("");
  std::string ver = OsReleaseValue(osr, "VERSION_ID");
  if (ver.empty()) ver = OsReleaseValue(osr, "VERSION");

  *r.mutable_slot_a() = BuildSlot(v1::SLOT_A, kLabelSlotA, running, next_boot, bs,
                                  has_state_file, upgrade_pending, ver);
  *r.mutable_slot_b() = BuildSlot(v1::SLOT_B, kLabelSlotB, running, next_boot, bs,
                                  has_state_file, upgrade_pending, ver);
  *r.mutable_boot() = PartitionByLabel(kLabelBoot);
  *r.mutable_home() = PartitionByLabel(kLabelHome);

  // Where an install may go.
  const auto& running_info = running == v1::SLOT_A ? r.slot_a() : r.slot_b();
  if (running == v1::SLOT_UNSPECIFIED) {
    r.set_target_blocked_reason("running slot could not be determined");
  } else if (running_info.health() == v1::SLOT_HEALTH_TRIAL) {
    r.set_target_blocked_reason("running slot is in trial: confirm or roll back first");
  } else {
    r.set_recommended_target(running == v1::SLOT_A ? v1::SLOT_B : v1::SLOT_A);
  }

  if (auto u = probe_->Usage("/home")) r.set_staging_free_bytes(u->avail);
  r.set_install_phase(v1::PHASE_IDLE);
  return r;
}

}  // namespace zion::ota
