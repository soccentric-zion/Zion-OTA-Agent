// The small text files on /boot that the agent shares with swupdate's scripts, boot-watchdog.sh and
// swupdate-bootcheck.sh (boot_state), or keeps for itself (the install journal). key=value lines;
// the shell scripts ignore keys they do not know.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

inline constexpr const char* kBootStatePath = "/boot/boot_state";
inline constexpr const char* kJournalPath = "/boot/ota_journal";
inline constexpr const char* kSlotBMarker = "/boot/slot_b";
inline constexpr const char* kUpgradePending = "/boot/upgrade_pending";
inline constexpr const char* kRollbackB = "/boot/rollback_b";  // U-Boot rolls back to B, not A
inline constexpr const char* kBootOk = "/boot/boot_ok";

v1::Slot OtherSlot(v1::Slot s);

struct BootStateFile {
  v1::Slot slot = v1::SLOT_UNSPECIFIED;  // the slot this state describes
  uint32_t tries_remaining = 0;
  bool confirmed = false;
  bool rollback = false;                        // a rollback was decided but may not be complete
  v1::Slot failed_slot = v1::SLOT_UNSPECIFIED;  // the slot we last rolled back from

  static BootStateFile Parse(const std::string& text);
  std::string Format() const;
};

// Written before swupdate may touch anything, removed when the new slot is confirmed or the install
// is undone. It is what makes an interrupted install recoverable.
struct InstallJournal {
  std::string install_id, package_id;
  std::string boot_id;                          // boot in which the install ran
  v1::Slot target = v1::SLOT_UNSPECIFIED;
  bool installed = false;                       // the install finished; only the reboot is missing
  std::map<std::string, std::string> sha256;    // kernel files of the running slot -> hash before the install

  static std::optional<InstallJournal> Parse(const std::string& text);
  std::string Format() const;
};

}  // namespace zion::ota
