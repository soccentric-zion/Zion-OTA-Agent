// swupdate's control socket: whether it is installing (GET_STATUS) and its messages (NOTIFY_STREAM).
#pragma once
#include <string>
#include <vector>

namespace zion::ota {

enum class SwupdateState { kUnreachable, kBusy, kIdle, kIdleLastSucceeded };

SwupdateState QuerySwupdate(const std::string& ctrl_socket);

struct SwupdateNotice {
  int status = 0, error = 0, level = 0;  // error != 0: the install as a whole failed
  std::string text;
};

// Everything swupdate reports from the moment of construction. swupdate waits for a slow reader, so
// poll fd() and call Read().
class SwupdateNotices {
 public:
  explicit SwupdateNotices(const std::string& ctrl_socket);
  ~SwupdateNotices();
  SwupdateNotices(const SwupdateNotices&) = delete;
  SwupdateNotices& operator=(const SwupdateNotices&) = delete;
  int fd() const { return fd_; }         // -1 when not connected
  std::vector<SwupdateNotice> Read();    // what is there, without waiting

 private:
  int fd_ = -1;
  std::string buf_;
};

int ConnectUnix(const std::string& path);  // -1 on failure

}  // namespace zion::ota
