#include "boot_control.h"

#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "util/proc.h"

namespace fs = std::filesystem;

namespace zion::ota {
namespace {

std::string ReadAll(const std::string& p) {
  std::ifstream f(p);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
void Touch(const std::string& p) { std::ofstream(p).close(); }
v1::Slot Other(v1::Slot s) { return s == v1::SLOT_A ? v1::SLOT_B : v1::SLOT_A; }

}  // namespace

void BootControl::RemountBoot(bool rw) {
  if (run_) RunCommand({"mount", "-o", rw ? "remount,rw" : "remount,ro", "/boot"});
}

grpc::Status BootControl::Confirm(const v1::GetLayoutResponse& l, v1::Slot slot, bool force,
                                  std::string* detail) {
  const v1::SlotInfo* running = l.slot_a().running() ? &l.slot_a() : l.slot_b().running() ? &l.slot_b() : nullptr;
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kConfirmWrongSlot, "running slot unknown");
  if (slot != running->slot())
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kConfirmWrongSlot, "only the running slot can be confirmed");
  if (running->health() != v1::SLOT_HEALTH_TRIAL) {
    *detail = "slot is already confirmed";
    return grpc::Status::OK;
  }
  const std::string health = ReadAll(Path("/run/zion/health"));
  if (!force && health.compare(0, 4, "FAIL") == 0)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kHealthCheckFailing,
                "the device health check reports FAIL; fix it or confirm with force");

  RemountBoot(true);
  const std::string state_path = Path("/boot/boot_state");
  std::string st = ReadAll(state_path);
  const std::string slot_name = running->slot() == v1::SLOT_B ? "b" : "a";
  auto pos = st.find("confirmed=false");
  if (pos != std::string::npos) st.replace(pos, 15, "confirmed=true");
  else if (st.find("confirmed=true") == std::string::npos)
    st = "slot=" + slot_name + "\ntries_remaining=3\nconfirmed=true\n";
  { std::ofstream(state_path) << st; }
  Touch(Path("/boot/boot_ok"));  // consumed by boot.cmd.zion next boot: clears the rollback counter
  ::sync();
  RemountBoot(false);
  if (run_) {
    RunCommand({"fw_setenv", "upgrade_available", "0"});  // best effort, same as bootcount-reset
    RunCommand({"fw_setenv", "bootcount", "0"});
  }
  *detail = "slot confirmed";
  return grpc::Status::OK;
}

void BootControl::RestoreKernel() {
  RemountBoot(true);
  for (const char* f : {"Image", "system.dtb"}) {
    const std::string cur = Path(std::string("/boot/") + f), prev = cur + ".prev";
    std::error_code ec;
    if (fs::exists(prev, ec)) {
      fs::copy_file(prev, cur, fs::copy_options::overwrite_existing, ec);
      fs::remove(prev, ec);
    }
  }
  ::sync();
  RemountBoot(false);
}

grpc::Status BootControl::Rollback(const v1::GetLayoutResponse& l, std::string* detail, bool* reboot) {
  const v1::SlotInfo* running = l.slot_a().running() ? &l.slot_a() : l.slot_b().running() ? &l.slot_b() : nullptr;
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kNotReadyToReboot, "running slot unknown");
  const bool trial = running->health() == v1::SLOT_HEALTH_TRIAL;
  const bool pending = !running->next_boot() && l.boot_state().upgrade_pending();
  if (!trial && !pending)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kNotReadyToReboot, "nothing to roll back");

  // Slot to return to: the other one if we are running the trial slot, else the running one.
  const v1::Slot back = trial ? Other(running->slot()) : running->slot();
  RemountBoot(true);
  if (back == v1::SLOT_B) Touch(Path("/boot/slot_b"));
  else std::remove(Path("/boot/slot_b").c_str());
  for (const char* m : {"upgrade_pending", "boot_state", "boot_ok"})
    std::remove(Path(std::string("/boot/") + m).c_str());
  RemountBoot(false);
  RestoreKernel();
  if (run_) {
    RunCommand({"fw_setenv", "upgrade_available", "0"});
    RunCommand({"fw_setenv", "bootcount", "0"});
  }
  *reboot = trial;
  *detail = trial ? "rolled back; reboot required" : "pending update cancelled";
  return grpc::Status::OK;
}

void BootControl::Reboot(unsigned delay) {
  std::thread([this, delay] {
    std::this_thread::sleep_for(std::chrono::seconds(delay));
    ::sync();
    if (reboot_hook_) reboot_hook_(delay);
    else if (run_) RunCommand({"/sbin/reboot"});
  }).detach();
}

}  // namespace zion::ota
