// LiveValue: something read from the disk that clients ask for while an install saturates the card.
// Get() returns a value read after the call if the disk is fast enough, else the last one; the read then
// goes on in the background and is there for the next call.
#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace zion::ota {

template <class T>
class LiveValue {
 public:
  using Clock = std::chrono::steady_clock;

  // Reads once before it returns, so there always is a value.
  LiveValue(std::string name, std::function<T()> read) : name_(std::move(name)), read_(std::move(read)) {
    Refresh();
    thread_ = std::thread([this] { Loop(); });
  }
  ~LiveValue() {
    { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
    cv_.notify_all();
    thread_.join();
  }
  LiveValue(const LiveValue&) = delete;
  LiveValue& operator=(const LiveValue&) = delete;

  T Get(std::chrono::milliseconds wait, std::chrono::seconds* age = nullptr) {
    std::unique_lock<std::mutex> l(mu_);
    const uint64_t need = started_ + 1;
    wanted_ = true;
    cv_.notify_all();
    cv_.wait_for(l, wait, [&] { return stored_ >= need; });
    if (age) *age = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - read_at_);
    return value_;
  }

  // Reads now, however long it takes. Every later Get() returns this state or a newer one.
  void Refresh() {
    std::unique_lock<std::mutex> l(mu_);
    const uint64_t n = ++started_;
    l.unlock();
    const auto t0 = Clock::now();
    T v = read_();
    const double took = std::chrono::duration<double>(Clock::now() - t0).count();
    l.lock();
    if (n > stored_) {  // a read that started later may have been faster
      stored_ = n;
      value_ = std::move(v);
      read_at_ = t0;
    }
    const bool report = took > 1 && !slow_;
    slow_ = took > 1;
    cv_.notify_all();
    l.unlock();
    if (report)
      std::cerr << "zion-ota-agent: the disk is busy: reading " << name_ << " took " << took
                << " s; clients get the last known state meanwhile\n";
  }

 private:
  void Loop() {
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
      cv_.wait(l, [this] { return wanted_ || stop_; });
      if (stop_) return;
      wanted_ = false;
      l.unlock();
      Refresh();
      l.lock();
    }
  }

  const std::string name_;
  const std::function<T()> read_;
  std::mutex mu_;
  std::condition_variable cv_;
  T value_{};
  Clock::time_point read_at_{};
  uint64_t started_ = 0, stored_ = 0;  // numbers of reads
  bool wanted_ = false, stop_ = false, slow_ = false;
  std::thread thread_;
};

}  // namespace zion::ota
