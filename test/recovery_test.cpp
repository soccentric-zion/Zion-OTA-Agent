// Installer::Recover on the states that a power cut or a bootloader rollback leaves on /boot.
#include "fake_root.h"
#include "installer.h"

using namespace zion::ota;
using fakes::FakeRoot;

namespace {

struct Recovery : ::testing::Test {
  FakeRoot r;
  std::shared_ptr<BootControl> boot = std::make_shared<BootControl>(r.dir, false);

  void Begin(v1::Slot target) {
    InstallJournal j;
    j.install_id = "inst-1";
    j.package_id = std::string(32, 'a');
    j.target = target;
    ASSERT_TRUE(boot->BeginInstall(j).ok());
  }
  v1::InstallPhase Restart() {  // the agent starts
    Installer i({}, r.Reader(), std::make_shared<PackageStore>(r.dir + "/home/s"), std::make_shared<EventBus>(), boot);
    i.Recover();
    return i.phase();
  }
};

TEST_F(Recovery, PowerCutWhileWritingTheOtherSlot) {
  Begin(v1::SLOT_B);
  r.Boot('a');
  EXPECT_EQ(Restart(), v1::PHASE_IDLE);
  EXPECT_FALSE(r.Has("/boot/ota_journal"));
  auto l = r.Reader()->Layout();
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_B);
}

TEST_F(Recovery, PowerCutInPostInstallNeverConfirmsTheNewSlot) {
  r.Write("/boot/boot_state", "slot=a\ntries_remaining=3\nconfirmed=true\n");
  Begin(v1::SLOT_B);
  r.Write("/boot/slot_b", "");  // selected, but neither upgrade_pending nor boot_state written
  r.Boot('b');
  Restart();
  EXPECT_EQ(r.Reader()->Layout().slot_b().health(), v1::SLOT_HEALTH_TRIAL);
  EXPECT_TRUE(r.Has("/boot/upgrade_pending"));
  EXPECT_FALSE(r.Has("/boot/rollback_b"));
}

TEST_F(Recovery, UbootRolledBack) {
  Begin(v1::SLOT_B);
  r.Install('b');
  r.Remove("/boot/slot_b");  // what boot.cmd.zion does at the limit
  r.Remove("/boot/upgrade_pending");
  r.Boot('a');
  Restart();
  auto l = r.Reader()->Layout();
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Recovery, RollbackCleanedUpByTheBootWatchdogIsStillReported) {
  Begin(v1::SLOT_B);
  r.Install('b');
  ASSERT_TRUE(boot->MarkInstalled());
  for (const char* f : {"slot_b", "upgrade_pending", "boot_state"}) r.Remove(std::string("/boot/") + f);
  r.Boot('a');
  Restart();
  EXPECT_EQ(r.Reader()->Layout().slot_b().health(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Recovery, SlotAOnTrialMakesUbootReturnToB) {
  Begin(v1::SLOT_A);
  r.Boot('a');  // post-install was cut off before it armed the slot
  Restart();
  EXPECT_EQ(r.Reader()->Layout().slot_a().health(), v1::SLOT_HEALTH_TRIAL);
  EXPECT_TRUE(r.Has("/boot/upgrade_pending"));
  EXPECT_TRUE(r.Has("/boot/rollback_b"));
}

TEST_F(Recovery, NormalFirstBootKeepsTheTrial) {
  Begin(v1::SLOT_B);
  r.Install('b');
  ASSERT_TRUE(boot->MarkInstalled());
  EXPECT_EQ(Restart(), v1::PHASE_DONE_AWAITING_REBOOT);  // agent restart before the reboot
  r.Boot('b');
  const std::string state = r.Read("/boot/boot_state");
  EXPECT_EQ(Restart(), v1::PHASE_IDLE);
  EXPECT_EQ(r.Read("/boot/boot_state"), state);
  EXPECT_TRUE(r.Has("/boot/ota_journal"));  // still needed for a rollback
}

TEST_F(Recovery, ConfirmCutOffAfterItsDecisiveStep) {
  Begin(v1::SLOT_B);
  r.Install('b');
  r.Remove("/boot/upgrade_pending");
  r.Write("/boot/boot_state", "slot=b\ntries_remaining=3\nconfirmed=true\n");
  r.Boot('b');
  Restart();
  EXPECT_FALSE(r.Has("/boot/ota_journal"));
  EXPECT_EQ(r.Reader()->Layout().slot_b().health(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Recovery, CleanDeviceIsLeftAlone) {
  Restart();
  EXPECT_FALSE(r.Has("/boot/boot_state"));
}

}  // namespace
