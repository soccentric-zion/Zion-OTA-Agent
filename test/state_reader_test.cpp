#include <gtest/gtest.h>

#include "fake_probe.h"
#include "state_reader.h"

using namespace zion::ota;
using fakes::FakeProbe;

namespace {
StateReader Make(std::shared_ptr<FakeProbe> p) { return StateReader(p, "9.9.9"); }
}  // namespace

TEST(Info, ReadsIdentity) {
  auto i = Make(FakeProbe::Healthy()).Info();
  EXPECT_EQ(i.agent_version(), "9.9.9");
  EXPECT_EQ(i.api_version(), 1u);
  EXPECT_EQ(i.hostname(), "zion-kr260");
  EXPECT_EQ(i.os_name(), "Zion OS 1.4.0");
  EXPECT_EQ(i.os_version(), "1.4.0");
  EXPECT_EQ(i.board(), "Xilinx Kria KR260");
  EXPECT_EQ(i.hardware_revision(), "1.0");
  EXPECT_EQ(i.kernel(), "6.12.0-xilinx");
  EXPECT_EQ(i.uptime_seconds(), 1234u);
}

TEST(Layout, HealthySlotA) {
  auto l = Make(FakeProbe::Healthy()).Layout();
  EXPECT_TRUE(l.slot_a().running());
  EXPECT_FALSE(l.slot_b().running());
  EXPECT_TRUE(l.slot_a().next_boot());
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.slot_a().os_version(), "1.4.0");
  EXPECT_EQ(l.slot_a().partition().used_bytes(), 1500u);
  EXPECT_EQ(l.slot_b().partition().size_bytes(), 4000u);
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_UNKNOWN);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_B);
  EXPECT_TRUE(l.target_blocked_reason().empty());
  EXPECT_EQ(l.home().mountpoint(), "/home");
  EXPECT_EQ(l.home().device(), "/dev/sda5");
  EXPECT_EQ(l.pst().device(), "/dev/sda4");
  EXPECT_EQ(l.pst().mountpoint(), "/pst");
  EXPECT_EQ(l.pst().used_bytes(), 10u);
  EXPECT_EQ(l.staging_free_bytes(), 7900u);
  EXPECT_EQ(l.install_phase(), v1::PHASE_IDLE);
}

TEST(Layout, RunningSlotB) {
  auto p = FakeProbe::Healthy();
  p->root_device = "/dev/sda3";
  p->mounts.erase("/dev/sda2");
  p->mounts["/dev/sda3"] = {"/", "ext4"};
  p->exist.insert("/boot/slot_b");
  auto l = Make(p).Layout();
  EXPECT_TRUE(l.slot_b().running());
  EXPECT_TRUE(l.slot_b().next_boot());
  EXPECT_EQ(l.recommended_target(), v1::SLOT_A);
}

TEST(Layout, InstalledPendingBoot) {
  auto p = FakeProbe::Healthy();
  p->exist.insert("/boot/slot_b");
  p->exist.insert("/boot/upgrade_pending");
  p->files["/boot/boot_state"] = "slot=b\ntries_remaining=3\nconfirmed=false\n";
  auto l = Make(p).Layout();
  // Running A, but B is selected for the next boot and awaiting its first boot.
  EXPECT_TRUE(l.slot_a().running());
  EXPECT_FALSE(l.slot_a().next_boot());
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_PENDING_BOOT);
  EXPECT_TRUE(l.boot_state().upgrade_pending());
  EXPECT_EQ(l.boot_state().tries_remaining(), 3u);
  // A is the good, confirmed slot; it is not "on trial" because B is armed.
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_UNSPECIFIED);
  EXPECT_NE(l.target_blocked_reason().find("reboot"), std::string::npos);
}

TEST(Layout, RolledBackByUboot) {
  auto p = FakeProbe::Healthy();  // runs A; U-Boot removed slot_b and upgrade_pending
  p->files["/boot/boot_state"] = "slot=b\ntries_remaining=1\nconfirmed=false\n";
  auto l = Make(p).Layout();
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_FAILED);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_B);
}

TEST(Layout, NeverJudgedSlotIsOnTrial) {
  auto p = FakeProbe::Healthy();
  p->root_device = "/dev/sda3";
  p->exist.insert("/boot/slot_b");  // post-install was cut off: the state still describes A
  p->files["/boot/boot_state"] = "slot=a\ntries_remaining=3\nconfirmed=true\n";
  EXPECT_EQ(Make(p).Layout().slot_b().health(), v1::SLOT_HEALTH_TRIAL);
}

TEST(Layout, DamagedStateFileIsATrial) {
  auto p = FakeProbe::Healthy();
  p->files["/boot/boot_state"] = "";
  EXPECT_EQ(Make(p).Layout().slot_a().health(), v1::SLOT_HEALTH_TRIAL);
}

TEST(Layout, TrialSlotBlocksInstall) {
  auto p = FakeProbe::Healthy();
  p->root_device = "/dev/sda3";
  p->mounts.erase("/dev/sda2");
  p->mounts["/dev/sda3"] = {"/", "ext4"};
  p->exist.insert("/boot/slot_b");
  p->exist.insert("/boot/upgrade_pending");
  p->files["/boot/boot_state"] = "slot=b\ntries_remaining=2\nconfirmed=false\n";
  auto l = Make(p).Layout();
  EXPECT_EQ(l.slot_b().health(), v1::SLOT_HEALTH_TRIAL);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_UNSPECIFIED);
  EXPECT_NE(l.target_blocked_reason().find("trial"), std::string::npos);
}

TEST(Layout, ConfirmedStateFile) {
  auto p = FakeProbe::Healthy();
  p->files["/boot/boot_state"] = "slot=a\ntries_remaining=3\nconfirmed=true\n";
  auto l = Make(p).Layout();
  EXPECT_EQ(l.slot_a().health(), v1::SLOT_HEALTH_CONFIRMED);
  EXPECT_EQ(l.recommended_target(), v1::SLOT_B);
}

TEST(Layout, UnknownRootBlocks) {
  auto p = FakeProbe::Healthy();
  p->root_device = "/dev/nvme0n1p9";
  auto l = Make(p).Layout();
  EXPECT_FALSE(l.slot_a().running());
  EXPECT_FALSE(l.slot_b().running());
  EXPECT_EQ(l.recommended_target(), v1::SLOT_UNSPECIFIED);
  EXPECT_FALSE(l.target_blocked_reason().empty());
}

TEST(Helpers, OsRelease) {
  EXPECT_EQ(OsReleaseValue("A=1\nVERSION_ID=\"2.0\"\n", "VERSION_ID"), "2.0");
  EXPECT_EQ(OsReleaseValue("A=1\n", "B"), "");
  EXPECT_EQ(Trim("  x \n"), "x");
}
