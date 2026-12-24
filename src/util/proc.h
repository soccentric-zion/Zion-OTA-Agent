#pragma once
#include <string>
#include <vector>

namespace zion::ota {
// Runs a command and waits. Returns its exit status, or -1 if it could not be started.
int RunCommand(const std::vector<std::string>& argv);
// Starts a command with default signal handling (the agent blocks SIGTERM in all its threads, and a
// child would inherit that). stdout and stderr go to `out_fd` unless it is -1. Returns the pid or -1.
int Spawn(const std::vector<std::string>& argv, int out_fd);
}  // namespace zion::ota
