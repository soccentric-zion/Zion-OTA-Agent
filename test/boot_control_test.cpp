// Confirm / rollback / recovery on real files, including the states a power cut leaves behind.
#include "boot_control.h"

#include <chrono>
#include <cstdlib>
#include <thread>

#include "fake_root.h"

using namespace zion::ota;
using fakes::FakeRoot;

namespace {
InstallJournal JournalFor(v1::Slot target) {
  InstallJournal j;
  j.install_id = "inst-1";
  j.package_id = std::string(32, 'a');
  j.target = target;
  return j;
}
}  // namespace

TEST(BootFiles, RoundTrip) {
  BootStateFile s;
  s.slot = v1::SLOT_B; s.tries_remaining = 2; s.failed_slot = v1::SLOT_A;
  auto r = BootStateFile::Parse(s.Format());
  EXPECT_EQ(r.slot, v1::SLOT_B);
  EXPECT_EQ(r.tries_remaining, 2u);
  EXPECT_FALSE(r.confirmed);
  EXPECT_EQ(r.failed_slot, v1::SLOT_A);
  auto j = JournalFor(v1::SLOT_A);
  auto k = InstallJournal::Parse(j.Format());
  ASSERT_TRUE(k);
  EXPECT_EQ(k->install_id, "inst-1");
  EXPECT_FALSE(InstallJournal::Parse(""));
}

TEST(BootControl, BeginInstallDisarmsStaleBootOk) {
  FakeRoot r;
  BootControl b(r.dir, false);
  r.Write("/boot/boot_ok", "");
  ASSERT_TRUE(b.BeginInstall(JournalFor(v1::SLOT_B)).ok());
  EXPECT_FALSE(r.Has("/boot/boot_ok"));
  ASSERT_TRUE(b.Journal());
}

TEST(BootControl, ConfirmLeavesNothingThatCanRollBack) {
  FakeRoot r;
  BootControl b(r.dir, false);
  ASSERT_TRUE(b.BeginInstall(JournalFor(v1::SLOT_B)).ok());
  r.Install('b');
  r.Boot('b');
  std::string d;
  ASSERT_TRUE(b.Confirm(r.Reader()->Layout(), v1::SLOT_B, false, &d).ok());
  EXPECT_FALSE(r.Has("/boot/upgrade_pending"));  // U-Boot's counter is disarmed without boot_ok
  EXPECT_TRUE(r.Has("/boot/boot_ok"));
  EXPECT_TRUE(r.Has("/boot/slot_b"));
  EXPECT_NE(r.Read("/boot/boot_state").find("confirmed=true"), std::string::npos);
  EXPECT_FALSE(r.Has("/boot/ota_journal"));
  bool reboot = false;
  EXPECT_FALSE(b.Rollback(r.Reader()->Layout(), &d, &reboot).ok());
}

TEST(BootControl, ConfirmReportsWriteFailure) {
  FakeRoot r;
  BootControl b(r.dir, false);
  r.Install('b');
  r.Boot('b');
  r.Remove("/boot/boot_state");
  std::filesystem::create_directories(r.dir + "/boot/boot_state/x");  // cannot be replaced
  std::string d;
  EXPECT_FALSE(b.Confirm(r.Reader()->Layout(), v1::SLOT_B, false, &d).ok());
}

TEST(BootControl, RollbackReturnsToEitherSlot) {
  for (char trial : {'a', 'b'}) {
    FakeRoot r;
    BootControl b(r.dir, false);
    const char back = trial == 'a' ? 'b' : 'a';
    if (back == 'b') r.Write("/boot/slot_b", "");
    r.Boot(back);
    ASSERT_TRUE(b.BeginInstall(JournalFor(trial == 'a' ? v1::SLOT_A : v1::SLOT_B)).ok());
    r.Install(trial);
    r.Boot(trial);
    std::string d;
    bool reboot = false;
    ASSERT_TRUE(b.Rollback(r.Reader()->Layout(), &d, &reboot).ok());
    EXPECT_TRUE(reboot);
    EXPECT_EQ(r.Has("/boot/slot_b"), back == 'b');
    EXPECT_FALSE(r.Has("/boot/upgrade_pending"));
    EXPECT_FALSE(r.Has("/boot/rollback_b"));
    // Until the restart the slot is neither confirmable nor an install source.
    auto l = r.Reader()->Layout();
    EXPECT_EQ((trial == 'a' ? l.slot_a() : l.slot_b()).health(), v1::SLOT_HEALTH_FAILED);
    EXPECT_FALSE(b.Confirm(l, trial == 'a' ? v1::SLOT_A : v1::SLOT_B, true, &d).ok());
    r.Boot(back);
    l = r.Reader()->Layout();
    EXPECT_EQ((back == 'a' ? l.slot_a() : l.slot_b()).health(), v1::SLOT_HEALTH_CONFIRMED);
    EXPECT_EQ((trial == 'a' ? l.slot_a() : l.slot_b()).health(), v1::SLOT_HEALTH_FAILED);
  }
}

TEST(BootControl, RollbackDecisionBlocksConfirm) {
  FakeRoot r;
  BootControl b(r.dir, false);
  r.Install('b');
  r.Boot('b');
  r.Write("/boot/boot_state", "slot=b\ntries_remaining=0\nconfirmed=false\nrollback=true\n");
  std::string d;
  EXPECT_FALSE(b.Confirm(r.Reader()->Layout(), v1::SLOT_B, true, &d).ok());
}

// The unit's sandbox lets the agent talk to systemd but not write to /run/systemd, as reboot(8) does.
TEST(BootControl, RebootAsksSystemdAndReportsFailure) {
  const std::string old = getenv("PATH");
  for (const bool works : {false, true}) {
    FakeRoot r;
    r.Write("/systemctl", "#!/bin/sh\necho \"$@\" >> " + r.dir + "/log\nexit " + (works ? "0" : "1") + "\n");
    std::filesystem::permissions(r.dir + "/systemctl", std::filesystem::perms::owner_all);
    setenv("PATH", (r.dir + ":" + old).c_str(), 1);
    BootControl b(r.dir, true);
    b.Reboot(0);
    b.Reboot(0);  // one request is enough
    for (int i = 0; i < 500 && r.Read("/log").empty(); ++i)  // sync() can be slow
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_EQ(r.Read("/log"), "start --no-block --job-mode=replace-irreversibly reboot.target\n");
    EXPECT_EQ(b.RebootProblem().find("could not be restarted") == std::string::npos, works);
  }
  setenv("PATH", old.c_str(), 1);
}
