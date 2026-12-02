// StateReader: builds the GetInfo / GetLayout answers from a Probe.
// Read-only: it never writes to /boot or touches any partition.
#pragma once

#include <memory>
#include <string>

#include "probe.h"
#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

class StateReader {
 public:
  StateReader(std::shared_ptr<const Probe> probe, std::string agent_version)
      : probe_(std::move(probe)), agent_version_(std::move(agent_version)) {}

  v1::GetInfoResponse Info() const;
  v1::GetLayoutResponse Layout() const;
  uint64_t StagingFreeBytes() const;

 private:
  v1::Partition PartitionByLabel(const std::string& label) const;
  v1::SlotInfo BuildSlot(v1::Slot slot, const std::string& label, v1::Slot running,
                         v1::Slot next_boot, const v1::BootState& bs, bool has_state_file,
                         bool upgrade_pending, const std::string& running_version) const;

  std::shared_ptr<const Probe> probe_;
  std::string agent_version_;
};

// Helpers exposed for tests.
std::string Trim(std::string s);
std::string OsReleaseValue(const std::string& text, const std::string& key);

}  // namespace zion::ota
