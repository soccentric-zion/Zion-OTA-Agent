// A fake device root on disk, for tests that exercise the real file operations.
#pragma once
#include <gtest/gtest.h>
#include <stdlib.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "probe.h"
#include "state_reader.h"
#include "util/file.h"

namespace zion::ota::fakes {

struct FakeRoot {
  std::string dir;
  FakeRoot() {
    char t[] = "/tmp/zion-ota-rootXXXXXX";
    dir = mkdtemp(t);
    const char* parts[][2] = {{"boot", "sda1"}, {"rootfs-a", "sda2"}, {"rootfs-b", "sda3"}, {"pst", "sda4"}, {"home", "sda5"}};
    for (auto& p : parts) {
      Write(std::string("/dev/") + p[1], "");
      std::filesystem::create_directories(dir + "/dev/disk/by-partlabel");
      std::filesystem::create_symlink(std::string("../../") + p[1], dir + "/dev/disk/by-partlabel/" + p[0]);
    }
    Write("/etc/os-release", "VERSION_ID=\"1.4.0\"\n");
    Write("/etc/hwrevision", "zion kv260-1.0\n");
    Write("/boot/Image", "OLD-KERNEL");
    Write("/boot/system.dtb", "OLD-DTB");
    Boot('a');
  }
  ~FakeRoot() { std::filesystem::remove_all(dir); }

  // Starts a new boot from `slot`: new boot id, empty /run.
  void Boot(char slot) {
    static int n = 0;
    Write("/proc/self/mountinfo", std::string("1 0 8:2 / / rw - ext4 /dev/sda") + (slot == 'a' ? "2" : "3") + " rw\n");
    Write("/proc/sys/kernel/random/boot_id", "boot-" + std::to_string(++n) + "\n");
    std::filesystem::remove_all(dir + "/run");
  }
  // What the image handlers and post-install.sh leave behind.
  void Install(char target) {
    const std::string d = target == 'b' ? "/boot/slot-b" : "/boot";
    Write(d + "/Image", "NEW-KERNEL");
    Write(d + "/system.dtb", "NEW-DTB");
    Arm(target);
  }
  void Arm(char target) {
    if (target == 'b') Write("/boot/slot_b", ""); else Remove("/boot/slot_b");
    if (target == 'a') Write("/boot/rollback_b", ""); else Remove("/boot/rollback_b");
    Write("/boot/upgrade_pending", "");
    Write("/boot/boot_state", std::string("slot=") + target + "\ntries_remaining=3\nconfirmed=false\n");
  }
  void Write(const std::string& p, const std::string& s) {
    std::filesystem::create_directories(std::filesystem::path(dir + p).parent_path());
    std::ofstream(dir + p) << s;
  }
  std::string Read(const std::string& p) const { return ReadFileOrEmpty(dir + p); }
  bool Has(const std::string& p) const { return ::access((dir + p).c_str(), F_OK) == 0; }
  void Remove(const std::string& p) { std::filesystem::remove(dir + p); }

  std::shared_ptr<const StateReader> Reader() const {
    return std::make_shared<const StateReader>(std::shared_ptr<const Probe>(MakeRealProbe(dir)), "t");
  }
};

}  // namespace zion::ota::fakes
