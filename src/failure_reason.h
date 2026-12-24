// Finds out why swupdate failed. The progress socket only says that it did; the errors are in the
// notification stream of the control socket, between a lot of other output.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "errors.h"
#include "swupdate_status.h"

namespace zion::ota {

struct Failure {
  ErrorCode code = kSwupdateFailed;
  std::string text;  // a sentence for the user, never empty
};

class FailureReason {
 public:
  FailureReason() = default;
  void Add(const SwupdateNotice& n);
  // `client_status`: exit status of swupdate-client, for the case that swupdate gave no reason.
  Failure Result(int client_status) const;

 private:
  explicit FailureReason(bool started) : started_(started) {}

  bool started_ = false;                   // before that: left over from the previous install
  std::string cause_;                      // the first error of swupdate itself
  std::vector<std::string> script_lines_;  // stderr of the script that is running or failed
  bool ended_ = false;                     // later errors come from the clean-up
};

// Valid UTF-8 without control characters, as protobuf strings and terminals need it.
std::string CleanText(const std::string& s);

}  // namespace zion::ota
