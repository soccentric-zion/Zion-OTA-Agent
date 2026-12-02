// BootControl: the only code that WRITES boot state (/boot markers, U-Boot env, reboot).
// Mirrors what swupdate's post-install.sh and swupdate-bootcheck.sh do, so the agent and the
// existing scripts agree on the on-disk format. `root` is a path prefix (tests use a fake root);
// external commands (mount, fw_setenv, reboot) only run when `run_commands` is true.
#pragma once
#include <functional>
#include <string>

#include "errors.h"
#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

class BootControl {
 public:
  BootControl(std::string root, bool run_commands, std::function<void(unsigned)> reboot_hook = {})
      : root_(std::move(root)), run_(run_commands), reboot_hook_(std::move(reboot_hook)) {}

  // Marks the running slot good. Idempotent for an already confirmed slot.
  grpc::Status Confirm(const v1::GetLayoutResponse& layout, v1::Slot slot, bool force,
                       std::string* detail);
  // Returns to the previous slot (restores kernel/DTB, fixes markers). *reboot is true when the
  // running system must be restarted to complete it.
  grpc::Status Rollback(const v1::GetLayoutResponse& layout, std::string* detail, bool* reboot);
  // Restores /boot/{Image,system.dtb} from the *.prev backups taken by pre-install.sh.
  void RestoreKernel();
  void Reboot(unsigned delay_seconds);

 private:
  std::string Path(const std::string& p) const { return root_ + p; }
  void RemountBoot(bool rw);

  std::string root_;
  bool run_;
  std::function<void(unsigned)> reboot_hook_;
};

}  // namespace zion::ota
