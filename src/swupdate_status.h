// Asks the swupdate daemon over its control socket whether it is installing (GET_STATUS).
#pragma once
#include <string>

namespace zion::ota {

enum class SwupdateState { kUnreachable, kBusy, kIdle, kIdleLastSucceeded };

SwupdateState QuerySwupdate(const std::string& ctrl_socket);

int ConnectUnix(const std::string& path);  // -1 on failure

}  // namespace zion::ota
