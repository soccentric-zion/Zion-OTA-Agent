// Confirm / rollback / recovery on real files, including the states a power cut leaves behind.
#include "boot_control.h"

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
  j.sha256["Image"] = "abc";
  auto k = InstallJournal::Parse(j.Format());
  ASSERT_TRUE(k);
  EXPECT_EQ(k->sha256["Image"], "abc");
  EXPECT_FALSE(InstallJournal::Parse(""));
}

TEST(BootControl, BeginInstallDisarmsStaleBootOk) {
  FakeRoot r;
  BootControl b(r.dir, false);
  r.Write("/boot/boot_ok", "");
  ASSERT_TRUE(b.BeginInstall(JournalFor(v1::SLOT_B)).ok());
  EXPECT_FALSE(r.Has("/boot/boot_ok"));
  ASSERT_TRUE(b.Journal());
  EXPECT_EQ(b.Journal()->sha256.size(), 2u);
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
  EXPECT_FALSE(r.Has("/boot/Image.prev"));
  EXPECT_FALSE(r.Has("/boot/ota_journal"));
  EXPECT_EQ(r.Read("/boot/Image"), "NEW-KERNEL");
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
    EXPECT_EQ(r.Read("/boot/Image"), "OLD-KERNEL");
    EXPECT_EQ(r.Read("/boot/system.dtb"), "OLD-DTB");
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

TEST(BootControl, DamagedBackupIsNeverRestored) {
  FakeRoot r;
  BootControl b(r.dir, false);
  ASSERT_TRUE(b.BeginInstall(JournalFor(v1::SLOT_B)).ok());
  r.Write("/boot/Image.prev", "OLD-KE");  // power failed while pre-install was copying
  std::string d;
  ASSERT_TRUE(b.Revert(v1::SLOT_A, v1::SLOT_UNSPECIFIED, &d));
  EXPECT_EQ(r.Read("/boot/Image"), "OLD-KERNEL");
  EXPECT_EQ(d, "");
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
