// AutoConfirm: decides about a slot on trial from the health verdict in /run/zion/health.
//
//   confirm    PASS for `confirm_after` seconds without interruption
//   roll back  FAIL for `fail_after` seconds without interruption, or no confirmation by `deadline`
//              seconds after boot. At the deadline a current PASS may still complete its run.
//
// The health check rewrites the file every 15 s. A verdict that was not rewritten for `stale_after`
// seconds counts as no verdict: a dead health check must never confirm a slot.
//
// Time is CLOCK_BOOTTIME, so wall clock jumps do not matter. Nothing is stored: after an agent
// restart the PASS and FAIL runs start again and the deadline stays where it was.
#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "boot_control.h"
#include "state_reader.h"

namespace zion::ota {

struct AutoConfirmConfig {
  double confirm_after = 60;
  double fail_after = 120;  // zion-healthcheck itself reports STARTING, not FAIL, while booting
  double deadline = 600;
  double stale_after = 45;
};

double BootTimeSeconds();

class AutoConfirm {
 public:
  AutoConfirm(AutoConfirmConfig cfg, std::string root, std::shared_ptr<const StateReader> reader,
              std::shared_ptr<BootControl> boot, std::function<double()> now = BootTimeSeconds)
      : cfg_(cfg), health_path_(std::move(root) + "/run/zion/health"), reader_(std::move(reader)),
        boot_(std::move(boot)), now_(std::move(now)) {}
  ~AutoConfirm();

  void Start();  // evaluates once a second until the slot is decided
  // One evaluation. Returns false when nothing is left to decide in this boot, which is also how a
  // manual ConfirmSlot or Rollback cancels the automatic one.
  bool Tick();

 private:
  enum class Verdict { kNone, kPass, kFail };
  Verdict ReadVerdict(double now);
  bool Confirm(double now, const v1::GetLayoutResponse& layout, v1::Slot running);
  bool Rollback(double now, const v1::GetLayoutResponse& layout, const std::string& why);

  AutoConfirmConfig cfg_;
  std::string health_path_;
  std::shared_ptr<const StateReader> reader_;
  std::shared_ptr<BootControl> boot_;
  std::function<double()> now_;

  std::string signature_;       // identity of the last version of the health file
  double changed_at_ = -1;      // when it last changed
  Verdict verdict_ = Verdict::kNone;
  double pass_since_ = -1, fail_since_ = -1, retry_at_ = 0;

  std::mutex mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace zion::ota
