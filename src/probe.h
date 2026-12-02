// Probe: the only place the agent touches the host OS to *read* system state.
// StateReader depends on this interface, so it can be unit tested with a fake.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace zion::ota {

struct MountEntry {
  std::string mountpoint;
  std::string fstype;
};

struct FsUsage {
  uint64_t total = 0;
  uint64_t used = 0;
  uint64_t avail = 0;
};

class Probe {
 public:
  virtual ~Probe() = default;
  virtual std::optional<std::string> ReadFile(const std::string& path) const = 0;
  virtual bool Exists(const std::string& path) const = 0;
  // Device node (e.g. /dev/mmcblk1p2) for a filesystem label; "" if none.
  virtual std::string LabelDevice(const std::string& label) const = 0;
  // Device node of the filesystem mounted at "/"; "" if unknown.
  virtual std::string RootDevice() const = 0;
  virtual std::optional<MountEntry> MountFor(const std::string& device) const = 0;
  virtual std::optional<FsUsage> Usage(const std::string& mountpoint) const = 0;
  virtual uint64_t BlockSizeBytes(const std::string& device) const = 0;
};

// Probe backed by the real OS. `root` is a path prefix ("" or "/" = the real system);
// a directory tree can be used as a fake root for tests and development.
std::unique_ptr<Probe> MakeRealProbe(const std::string& root);

}  // namespace zion::ota
