#pragma once
#include <map>
#include <set>

#include "probe.h"

namespace zion::ota::fakes {

// In-memory Probe for unit tests.
struct FakeProbe : Probe {
  std::map<std::string, std::string> files;
  std::set<std::string> exist;                 // paths that exist without content
  std::map<std::string, std::string> labels;   // label -> device
  std::string root_device;
  std::map<std::string, MountEntry> mounts;    // device -> mount
  std::map<std::string, FsUsage> usage;        // mountpoint -> usage
  std::map<std::string, uint64_t> block_size;  // device -> bytes

  std::optional<std::string> ReadFile(const std::string& p) const override {
    auto it = files.find(p);
    return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
  }
  bool Exists(const std::string& p) const override { return files.count(p) || exist.count(p); }
  std::string LabelDevice(const std::string& l) const override {
    auto it = labels.find(l);
    return it == labels.end() ? "" : it->second;
  }
  std::string RootDevice() const override { return root_device; }
  std::optional<MountEntry> MountFor(const std::string& d) const override {
    auto it = mounts.find(d);
    return it == mounts.end() ? std::nullopt : std::optional<MountEntry>(it->second);
  }
  std::optional<FsUsage> Usage(const std::string& m) const override {
    auto it = usage.find(m);
    return it == usage.end() ? std::nullopt : std::optional<FsUsage>(it->second);
  }
  uint64_t BlockSizeBytes(const std::string& d) const override {
    auto it = block_size.find(d);
    return it == block_size.end() ? 0 : it->second;
  }

  // A healthy KR260 booted from slot A, confirmed.
  static std::shared_ptr<FakeProbe> Healthy() {
    auto p = std::make_shared<FakeProbe>();
    p->labels = {{"boot", "/dev/sda1"}, {"rootfs-a", "/dev/sda2"}, {"rootfs-b", "/dev/sda3"}, {"pst", "/dev/sda4"}, {"home", "/dev/sda5"}};
    p->root_device = "/dev/sda2";
    p->mounts = {{"/dev/sda1", {"/boot", "vfat"}}, {"/dev/sda2", {"/", "ext4"}}, {"/dev/sda4", {"/pst", "ext4"}}, {"/dev/sda5", {"/home", "ext4"}}};
    p->usage = {{"/boot", {100, 40, 60}}, {"/", {4000, 1500, 2500}}, {"/pst", {2000, 10, 1990}}, {"/home", {8000, 100, 7900}}};
    p->block_size = {{"/dev/sda1", 100}, {"/dev/sda2", 4000}, {"/dev/sda3", 4000}, {"/dev/sda4", 2000}, {"/dev/sda5", 8000}};
    p->files["/etc/hostname"] = "zion-kr260\n";
    p->files["/etc/os-release"] = "PRETTY_NAME=\"Zion OS 1.4.0\"\nVERSION_ID=\"1.4.0\"\n";
    p->files["/proc/device-tree/model"] = std::string("Xilinx Kria KR260\0", 18);
    p->files["/etc/swupdate/swupdate.cfg"] = "identify: { name = \"zion\"; hardware-revision = \"1.0\"; };\n";
    p->files["/proc/sys/kernel/osrelease"] = "6.12.0-xilinx\n";
    p->files["/etc/machine-id"] = "abc123\n";
    p->files["/proc/uptime"] = "1234.56 4000.00\n";
    return p;
  }
};

}  // namespace zion::ota::fakes
