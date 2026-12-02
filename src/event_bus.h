// EventBus: bounded history of InstallEvents with monotonic sequence numbers, so a client that
// reconnects (tunnel drop) can resume from the last sequence it saw.
#pragma once
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

class EventBus {
 public:
  explicit EventBus(size_t capacity = 2000) : cap_(capacity) {}

  uint64_t Append(v1::InstallEvent e) {
    std::lock_guard<std::mutex> l(mu_);
    e.set_sequence(++seq_);
    ev_.push_back(std::move(e));
    if (ev_.size() > cap_) ev_.pop_front();
    cv_.notify_all();
    return seq_;
  }
  // Clears history for a new install (sequence keeps counting up).
  void Reset() { std::lock_guard<std::mutex> l(mu_); ev_.clear(); }
  // Events with sequence > after; waits up to `timeout` if there are none yet.
  std::vector<v1::InstallEvent> WaitAfter(uint64_t after, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> l(mu_);
    cv_.wait_for(l, timeout, [&] { return !ev_.empty() && ev_.back().sequence() > after; });
    std::vector<v1::InstallEvent> out;
    for (const auto& e : ev_) if (e.sequence() > after) out.push_back(e);
    return out;
  }
  uint64_t Last() const { std::lock_guard<std::mutex> l(mu_); return seq_; }

 private:
  size_t cap_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<v1::InstallEvent> ev_;
  uint64_t seq_ = 0;
};

}  // namespace zion::ota
