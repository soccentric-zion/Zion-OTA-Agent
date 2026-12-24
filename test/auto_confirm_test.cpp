// The automatic decision with a fake clock and a fake device root.
#include "auto_confirm.h"

#include "fake_root.h"

using namespace zion::ota;
using fakes::FakeRoot;

namespace {

struct Auto : ::testing::Test {
  FakeRoot r;
  double t = 20;  // seconds since boot
  std::shared_ptr<BootControl> boot = std::make_shared<BootControl>(r.dir, false);
  std::unique_ptr<AutoConfirm> a;
  bool more = true;
  int n = 0;

  void SetUp() override {
    r.Install('b');
    r.Boot('b');
    Restart();
  }
  void Restart() {
    a = std::make_unique<AutoConfirm>(AutoConfirmConfig{}, r.dir, r.Reader(), boot, [this] { return t; });
  }
  void Health(const std::string& s) {  // atomic replacement, like zion-healthcheck
    r.Write("/run/zion/health.new", s + "\n" + std::to_string(++n));
    std::filesystem::rename(r.dir + "/run/zion/health.new", r.dir + "/run/zion/health");
  }
  // Runs until `end`; the health check writes `verdict` every 15 s ("" = it does not write).
  void RunUntil(double end, const std::string& verdict) {
    for (double next = t; more && t < end; t += 1) {
      if (!verdict.empty() && t >= next) { Health(verdict); next = t + 15; }
      more = a->Tick();
    }
  }
  v1::SlotHealth B() { return r.Reader()->Layout().slot_b().health(); }
  bool Undecided() { return more && B() == v1::SLOT_HEALTH_TRIAL; }
};

TEST_F(Auto, ConfirmsAfterSixtySecondsOfPass) {
  RunUntil(80, "PASS: all");
  EXPECT_TRUE(Undecided());
  RunUntil(82, "PASS: all");
  EXPECT_FALSE(more);
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Auto, AnInterruptionRestartsTheRun) {
  RunUntil(70, "PASS: all");
  RunUntil(72, "FAIL: x");
  RunUntil(130, "PASS: all");
  EXPECT_TRUE(Undecided());
  RunUntil(135, "PASS: all");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Auto, StartingAndUnknownAreNeitherPassNorFail) {
  for (const char* v : {"STARTING: x", "UNKNOWN: health check is not running"}) {
    RunUntil(t + 50, "PASS: all");
    RunUntil(t + 100, "FAIL: x");
    RunUntil(t + 16, v);  // ends the FAIL run, and does not continue a PASS run
    RunUntil(t + 100, "FAIL: x");
    RunUntil(t + 16, v);
    EXPECT_TRUE(Undecided());
  }
  RunUntil(602, "UNKNOWN: x");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, ADeadHealthCheckNeverConfirms) {
  Health("PASS: all");
  RunUntil(599, "");
  EXPECT_TRUE(Undecided());
  RunUntil(602, "");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
  EXPECT_FALSE(r.Has("/boot/slot_b"));
}

TEST_F(Auto, ShortFailureIsTolerated) {
  RunUntil(130, "FAIL: starting");
  EXPECT_TRUE(Undecided());
  RunUntil(200, "PASS: all");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Auto, SustainedFailureRollsBack) {
  RunUntil(139, "FAIL: istate");
  EXPECT_TRUE(Undecided());
  RunUntil(142, "FAIL: istate");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, NoVerdictRollsBackAtTheDeadline) {
  RunUntil(599, "STARTING: x");
  EXPECT_TRUE(Undecided());
  RunUntil(602, "STARTING: x");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, PassAtTheDeadlineMayComplete) {
  RunUntil(580, "STARTING: x");
  RunUntil(630, "PASS: all");
  EXPECT_TRUE(Undecided());
  RunUntil(645, "PASS: all");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Auto, FailureAfterTheDeadlineRollsBackAtOnce) {
  RunUntil(580, "STARTING: x");
  RunUntil(610, "PASS: all");
  RunUntil(612, "FAIL: x");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, AgentRestartRestartsTheRunButNotTheDeadline) {
  RunUntil(70, "PASS: all");
  Restart();
  RunUntil(125, "PASS: all");
  EXPECT_TRUE(Undecided());
  RunUntil(590, "STARTING: x");
  Restart();
  RunUntil(602, "STARTING: x");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, ManualDecisionCancels) {
  RunUntil(50, "PASS: all");
  std::string d;
  bool reboot;
  ASSERT_TRUE(boot->Rollback(r.Reader()->Layout(), &d, &reboot).ok());
  RunUntil(200, "PASS: all");
  EXPECT_FALSE(more);
  EXPECT_EQ(B(), v1::SLOT_HEALTH_FAILED);
}

TEST_F(Auto, ManualConfirmWinsOverLaterFailure) {
  std::string d;
  ASSERT_TRUE(boot->Confirm(r.Reader()->Layout(), v1::SLOT_B, false, &d).ok());
  RunUntil(700, "FAIL: x");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

TEST_F(Auto, AnArmedUpdateDoesNotPutTheRunningSlotOnTrial) {
  r.Remove("/boot/slot_b");
  r.Boot('a');
  r.Arm('b');  // installed, not rebooted yet
  EXPECT_FALSE(a->Tick());
  EXPECT_NE(r.Read("/boot/boot_state").find("confirmed=false"), std::string::npos);
}

TEST_F(Auto, RetriesWhenBootCannotBeWritten) {
  r.Remove("/boot/upgrade_pending");
  std::filesystem::create_directories(r.dir + "/boot/upgrade_pending/x");  // cannot be unlinked
  RunUntil(90, "PASS: all");
  EXPECT_TRUE(Undecided());
  std::filesystem::remove_all(r.dir + "/boot/upgrade_pending");
  RunUntil(110, "PASS: all");
  EXPECT_EQ(B(), v1::SLOT_HEALTH_CONFIRMED);
}

}  // namespace
