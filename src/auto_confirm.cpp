#include "auto_confirm.h"

#include <sys/stat.h>
#include <time.h>

#include <chrono>
#include <iostream>

#include "util/file.h"

namespace zion::ota {
namespace {
constexpr double kRetrySeconds = 10;  // after /boot could not be written
constexpr unsigned kRebootDelay = 2;
}  // namespace

double BootTimeSeconds() {
  timespec t{};
  ::clock_gettime(CLOCK_BOOTTIME, &t);
  return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

AutoConfirm::~AutoConfirm() {
  { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
  cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

void AutoConfirm::Start() {
  thread_ = std::thread([this] {
    std::unique_lock<std::mutex> l(mu_);
    while (!stop_) {
      l.unlock();
      const bool more = Tick();
      l.lock();
      if (!more) return;
      cv_.wait_for(l, std::chrono::seconds(1), [this] { return stop_; });
    }
  });
}

AutoConfirm::Verdict AutoConfirm::ReadVerdict(double now) {
  struct stat st;
  if (::stat(health_path_.c_str(), &st) == 0) {
    // The modification time only serves to see that the file was rewritten, never as a time.
    const std::string sig = std::to_string(st.st_ino) + ":" + std::to_string(st.st_size) + ":" +
                            std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec);
    const std::string text = sig == signature_ ? "" : ReadFileOrEmpty(health_path_);
    if (!text.empty()) {  // empty: caught in the middle of a rewrite, look again next time
      signature_ = sig;
      changed_at_ = now;
      verdict_ = text.compare(0, 4, "PASS") == 0 ? Verdict::kPass
               : text.compare(0, 4, "FAIL") == 0 ? Verdict::kFail : Verdict::kNone;
    }
  }
  return changed_at_ >= 0 && now - changed_at_ <= cfg_.stale_after ? verdict_ : Verdict::kNone;
}

bool AutoConfirm::Tick() {
  auto boot = boot_->Lock();
  const auto layout = reader_->Layout();
  const v1::SlotInfo* running = layout.slot_a().running() ? &layout.slot_a()
                              : layout.slot_b().running() ? &layout.slot_b() : nullptr;
  if (!running) return true;  // no device node yet; the boot watchdog still limits the trial
  if (running->health() != v1::SLOT_HEALTH_TRIAL) return false;

  const double now = now_();
  const Verdict v = ReadVerdict(now);
  if (v != Verdict::kPass) pass_since_ = -1;
  else if (pass_since_ < 0) pass_since_ = now;
  if (v != Verdict::kFail) fail_since_ = -1;
  else if (fail_since_ < 0) fail_since_ = now;
  if (now < retry_at_) return true;

  const auto st = boot_->StateFile();
  if (st && st->rollback) return Rollback(now, layout, "an earlier rollback was not completed");
  if (v == Verdict::kPass) return now - pass_since_ < cfg_.confirm_after || Confirm(now, layout, running->slot());
  if (v == Verdict::kFail && now - fail_since_ >= cfg_.fail_after)
    return Rollback(now, layout, "the health check keeps failing: " + ReadFileOrEmpty(health_path_));
  if (now >= cfg_.deadline) return Rollback(now, layout, "the slot was not healthy in time");
  return true;
}

bool AutoConfirm::Confirm(double now, const v1::GetLayoutResponse& layout, v1::Slot running) {
  std::string detail;
  const auto st = boot_->Confirm(layout, running, false, &detail);
  std::cerr << "zion-ota-agent: automatic confirmation: " << (st.ok() ? detail : st.error_message()) << "\n";
  if (!st.ok()) retry_at_ = now + kRetrySeconds;
  return !st.ok();
}

bool AutoConfirm::Rollback(double now, const v1::GetLayoutResponse& layout, const std::string& why) {
  std::cerr << "zion-ota-agent: automatic rollback: " << why << "\n";
  std::string detail;
  bool reboot = false;
  const auto st = boot_->Rollback(layout, &detail, &reboot);
  std::cerr << "zion-ota-agent: automatic rollback: " << (st.ok() ? detail : st.error_message()) << "\n";
  if (!st.ok()) {
    retry_at_ = now + kRetrySeconds;
    return true;
  }
  if (reboot) boot_->Reboot(kRebootDelay);
  return false;
}

}  // namespace zion::ota
