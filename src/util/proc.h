#pragma once
#include <string>
#include <vector>

namespace zion::ota {
// Runs a command and waits. Returns its exit status, or -1 if it could not be started.
int RunCommand(const std::vector<std::string>& argv);
}  // namespace zion::ota
