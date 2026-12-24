#include "swupdate_status.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>

namespace zion::ota {
namespace {

// swupdate's ipc_message (network_ipc.h) as laid out on LP64. Verified against swupdate 2025.12.
struct IpcMessage {
  int32_t magic, type;
  union {
    struct { int32_t current, last_result, error; char desc[2048]; } status;
    char raw[3112];
  } data;
};
static_assert(sizeof(IpcMessage) == 3120, "must match sizeof(ipc_message)");
constexpr int32_t kMagic = 0x14052001, kAck = 1, kGetStatus = 3;
constexpr int32_t kStatusIdle = 0, kResultSuccess = 3;

bool Exchange(int fd, IpcMessage* m) {
  if (::send(fd, m, sizeof *m, MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof *m)) return false;
  return ::recv(fd, m, sizeof *m, MSG_WAITALL) == static_cast<ssize_t>(sizeof *m);
}

}  // namespace

int ConnectUnix(const std::string& path) {
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  if (path.size() >= sizeof a.sun_path) return -1;
  std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { ::close(fd); return -1; }
  return fd;
}

SwupdateState QuerySwupdate(const std::string& ctrl_socket) {
  // swupdate answers with queued notifications first; the real state comes once they are drained.
  for (int i = 0; i < 1000; ++i) {
    const int fd = ConnectUnix(ctrl_socket);
    if (fd < 0) return SwupdateState::kUnreachable;
    const timeval tv{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    IpcMessage m{};
    m.magic = kMagic;
    m.type = kGetStatus;
    const bool ok = Exchange(fd, &m);
    ::close(fd);
    if (!ok || m.type != kAck) return SwupdateState::kUnreachable;
    if (m.data.status.desc[0] != 0) continue;
    if (m.data.status.current != kStatusIdle) return SwupdateState::kBusy;
    return m.data.status.last_result == kResultSuccess ? SwupdateState::kIdleLastSucceeded : SwupdateState::kIdle;
  }
  return SwupdateState::kBusy;
}

}  // namespace zion::ota
