// Installer: runs one install at a time by driving swupdate (via swupdate-client over swupdate's
// control socket) and translating swupdate's progress-socket messages into InstallEvents.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "boot_control.h"
#include "errors.h"
#include "event_bus.h"
#include "package_inspector.h"
#include "package_store.h"
#include "state_reader.h"
#include "swupdate_status.h"

namespace zion::ota {

struct InstallerConfig {
  std::string swupdate_client = "/usr/bin/swupdate-client";
  std::string ctrl_socket = "/tmp/sockinstctrl";
  std::string progress_socket = "/tmp/swupdateprog";
  std::string pubkey_path = "/etc/swupdate/swupdate-public.pem";
};

// swupdate's progress_msg (progress_ipc.h, API 2.0). Layout verified against swupdate 2025.12.
struct __attribute__((packed)) SwProgressMsg {
  uint32_t apiversion, status, dwl_percent;
  unsigned long long dwl_bytes;
  uint32_t nsteps, cur_step, cur_percent;
  char cur_image[256];
  char hnd_name[64];
  uint32_t source, infolen;
  char info[2048];
};
enum SwStatus : uint32_t { SW_IDLE, SW_START, SW_RUN, SW_SUCCESS, SW_FAILURE, SW_DOWNLOAD, SW_DONE, SW_SUBPROCESS, SW_PROGRESS };

class Installer {
 public:
  Installer(InstallerConfig cfg, std::shared_ptr<const StateReader> reader,
            std::shared_ptr<PackageStore> store, std::shared_ptr<EventBus> bus,
            std::shared_ptr<BootControl> boot, std::function<void()> before_end = {});
  ~Installer();

  // Call once before serving: finishes or undoes whatever a power cut, a rollback by the bootloader
  // or an agent restart left behind. Waits in the background if swupdate is still working.
  void Recover();

  grpc::Status Start(const v1::StartInstallRequest& req, v1::StartInstallResponse* resp);
  grpc::Status Cancel(const std::string& install_id, std::string* detail, bool* cancelled);

  // Runs a boot-state change of a client while no install can run or start.
  grpc::Status Exclusive(const std::function<grpc::Status()>& fn);

  bool Active() const;                       // an install is running right now
  v1::InstallPhase phase() const;
  std::string install_id() const;
  bool Owns(const std::string& id) const;    // id is empty (= current/last) or matches

 private:
  grpc::Status Check(const v1::StartInstallRequest& req, std::string* pkg, InstallJournal* j, std::string* version);
  void Run(std::string pkg_path, InstallJournal j);
  void ResumeInstall(InstallJournal j);
  SwupdateState WaitForSwupdate();           // until it is idle, gone, or the agent stops
  bool Armed(v1::Slot target) const;         // the slot is completely set up for its first boot
  void Undo(v1::Slot target, std::string* error);
  void Finish(v1::InstallPhase p, const std::string& error, uint32_t code);
  void Emit(v1::InstallPhase phase, uint32_t percent, const std::string& step = "",
            uint32_t step_percent = 0, const std::string& log = "", const std::string& error = "",
            uint32_t code = 0);
  void SetPhase(v1::InstallPhase p);

  InstallerConfig cfg_;
  std::shared_ptr<const StateReader> reader_;
  std::shared_ptr<PackageStore> store_;
  std::shared_ptr<EventBus> bus_;
  std::shared_ptr<BootControl> boot_;
  std::function<void()> before_end_;  // runs before the end of an install is reported

  mutable std::mutex mu_;
  v1::InstallPhase phase_ = v1::PHASE_IDLE;
  std::string install_id_;
  bool active_ = false;
  bool resuming_ = false;
  std::atomic<bool> cancel_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<int> child_{0};
  std::thread worker_;
};

}  // namespace zion::ota
