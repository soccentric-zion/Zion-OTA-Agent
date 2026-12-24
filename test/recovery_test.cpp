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

TEST_F(Recovery, PowerCutWhileWritingSharedKernel) {
  Begin(v1::SLOT_B);
  r.Write("/boot/Image.prev", "OLD-KERNEL");
  r.Write("/boot/system.dtb.prev", "OLD-DTB");
  r.Write("/boot/Image", "NEW-K");
  r.Boot('a');
  EXPECT_EQ(Restart(), v1::PHASE_IDLE);
  EXPECT_EQ(r.Read("/boot/Image"), "OLD-KERNEL");
  EXPECT_FALSE(r.Has("/boot/Image.prev"));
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
  EXPECT_EQ(r.Read("/boot/Image"), "OLD-KERNEL");
  auto l = r.Reader()->Layout();
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_FAILED);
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
  EXPECT_FALSE(r.Has("/boot/Image.prev"));
  EXPECT_EQ(r.Read("/boot/Image"), "NEW-KERNEL");
  EXPECT_EQ(r.Reader()->Layout().slot_b().health(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Recovery, PerSlotKernelOfTheOtherSlotIsNotTouched) {
  r.Write("/boot/slot_b", "");
  r.Write("/boot/slot-b/Image", "KERNEL-B");
  r.Write("/boot/slot-b/system.dtb", "DTB-B");
  r.Boot('b');
  Begin(v1::SLOT_A);
  r.Write("/boot/Image", "NEW-K");  // half-written kernel of slot A
  std::string d;
  EXPECT_TRUE(boot->Revert(v1::SLOT_B, v1::SLOT_UNSPECIFIED, &d));
  EXPECT_EQ(d, "");
  EXPECT_EQ(r.Read("/boot/slot-b/Image"), "KERNEL-B");
  EXPECT_TRUE(r.Has("/boot/slot_b"));
}

TEST_F(Recovery, CleanDeviceIsLeftAlone) {
  Restart();
  EXPECT_FALSE(r.Has("/boot/boot_state"));
}

}  // namespace
