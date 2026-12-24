// Message sequences as recorded from swupdate 2025.12.
#include "failure_reason.h"

#include <gtest/gtest.h>

using namespace zion::ota;

namespace {
const SwupdateNotice kStart{1, 0, 3, "Software Update started !"};
const SwupdateNotice kEnd{4, 1, 1, "Installation failed !"};
SwupdateNotice Script(const std::string& s) { return {4, 0, 1, "ERROR util.c : read_lines_notify : 1169 : " + s}; }
SwupdateNotice Own(const std::string& s) { return {4, 0, 1, "ERROR installer.c : install_images : 379 : " + s}; }
SwupdateNotice Returned(int n) { return {2, 0, 4, "[__run_cmd] : /tmp/scripts/x.sh preinst  command returned " + std::to_string(n)}; }

Failure Of(std::initializer_list<SwupdateNotice> l) {
  FailureReason r;
  r.Add(kStart);
  for (const auto& n : l) r.Add(n);
  return r.Result(1);
}
}  // namespace

TEST(FailureReason, PreinstallScriptLine) {
  auto f = Of({Script("benign"), Returned(0), Script("warning"), Script("[swupdate pre-install] ERROR: /pst is not mounted"),
               Returned(1), Own("execute preinstall scripts failed"), kEnd, Script("ERROR: clean-up noise"), Own("later")});
  EXPECT_EQ(f.code, kPackageRefused);
  EXPECT_EQ(f.text, "The package's own checks refused the install: /pst is not mounted");
}

TEST(FailureReason, ScriptWithoutErrorLine) {
  auto f = Of({Script("a"), Script("cat: /run/x: No such file"), Returned(1), Own("execute postinstall scripts failed"), kEnd});
  EXPECT_EQ(f.code, kActivationFailed);
  EXPECT_NE(f.text.find("cat: /run/x: No such file"), std::string::npos);
  f = Of({Script("benign"), Returned(0), Own("execute postinstall scripts failed"), kEnd});
  EXPECT_NE(f.text.find("gave no reason"), std::string::npos);
}

TEST(FailureReason, FirstErrorOfSwupdateWins) {
  auto f = Of({Script("benign"), Returned(0), Own("HASH mismatch : aa <--> bb"), Own("something else"), kEnd});
  EXPECT_EQ(f.code, kChecksumMismatch);
  EXPECT_EQ(f.text, "The package is damaged: HASH mismatch : aa <--> bb");
}

// swupdate first replays what is left in its queue from the previous install.
TEST(FailureReason, IgnoresThePreviousInstall) {
  FailureReason r;
  for (const auto& n : {Own("old error"), kEnd, Script("old clean-up")}) r.Add(n);
  EXPECT_NE(r.Result(1).text.find("without giving a reason"), std::string::npos);
  for (const auto& n : {kStart, Own("new error"), kEnd}) r.Add(n);
  EXPECT_EQ(r.Result(1).text, "swupdate could not install the package: new error");
}

TEST(FailureReason, NeverEmpty) {
  EXPECT_NE(Of({}).text.find("without giving a reason"), std::string::npos);
  EXPECT_FALSE(Of({kEnd}).text.empty());
  EXPECT_FALSE(Of({Own("")}).text.empty());
}

TEST(FailureReason, TextIsValidUtf8) {
  EXPECT_EQ(CleanText("caf\xC3\xA9 \xE2\x80\x94 x\t\n"), "caf\xC3\xA9 \xE2\x80\x94 x");
  EXPECT_EQ(CleanText("a\xFF\xC3"), "a??");
  auto f = Of({Own(std::string(280, 'x') + std::string(40, '\xC3') + "\xA9"), kEnd});
  EXPECT_EQ(CleanText(f.text), f.text);
}
