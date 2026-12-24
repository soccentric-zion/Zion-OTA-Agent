// BootControl: the only code that WRITES boot state (/boot markers, U-Boot env, reboot).
// Agrees on the on-disk format with swupdate's post-install.sh, boot-watchdog.sh and boot.cmd.zion.
// `root` is a path prefix (tests use a fake root); external commands (mount, fw_setenv, reboot)
// only run when `run_commands` is true.
//
// Every operation is ordered so that a power cut at any point leaves a state from which U-Boot, the
// boot watchdog or the agent's own recovery ends on one bootable slot with its own kernel.
#pragma once
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "boot_files.h"
#include "errors.h"
#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

class BootControl {
 public:
  BootControl(std::string root, bool run_commands, std::function<void(unsigned)> reboot_hook = {})
      : root_(std::move(root)), run_(run_commands), reboot_hook_(std::move(reboot_hook)) {}

  // Hold this from reading the layout until the operation based on it is done, so that manual and
  // automatic confirm/rollback and the installer cannot interleave.
  std::unique_lock<std::mutex> Lock() { return std::unique_lock<std::mutex>(mu_); }

  // Marks the running slot good. Idempotent for an already confirmed slot.
  grpc::Status Confirm(const v1::GetLayoutResponse& layout, v1::Slot slot, bool force,
                       std::string* detail);
  // Returns to the previous slot (restores kernel/DTB, fixes markers). *reboot is true when the
  // running system must be restarted to complete it.
  grpc::Status Rollback(const v1::GetLayoutResponse& layout, std::string* detail, bool* reboot);

  // Records the shared boot files and disarms leftovers of earlier updates, before swupdate runs.
  grpc::Status BeginInstall(InstallJournal j);
  bool MarkInstalled();
  // Makes `back` the only bootable slot again. `failed` is reported as failed (or unspecified).
  bool Revert(v1::Slot back, v1::Slot failed, std::string* detail);
  // Puts `slot` on trial when post-install was cut off after selecting it.
  bool ArmTrial(v1::Slot slot);
  void ForgetInstall();  // drops the journal and the kernel backups

  std::optional<InstallJournal> Journal() const;
  std::optional<BootStateFile> StateFile() const;
  std::string BootId() const;
  void Reboot(unsigned delay_seconds);

 private:
  std::string Path(const std::string& p) const { return root_ + p; }
  void RemountBoot(bool rw);
  bool RestoreKernel(std::string* detail);
  bool SetEnv(const char* name, const char* value);

  std::string root_;
  bool run_;
  std::function<void(unsigned)> reboot_hook_;
  std::mutex mu_;
};

}  // namespace zion::ota
