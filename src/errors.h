// Stable error codes (see Plan.md section 5.1). Carried in the gRPC status message as "[code] text".
#pragma once
#include <string>

#include <grpcpp/support/status.h>

namespace zion::ota {

enum ErrorCode : int {
  kSignatureInvalid = 1001,
  kHardwareIncompatible = 1002,
  kDowngradeRefused = 1003,
  kNoSpace = 1004,
  kSlotInTrial = 1005,
  kTargetIsRunning = 1006,
  kInstallInProgress = 1007,
  kStateChanged = 1008,
  kSwupdateFailed = 1009,
  kChecksumMismatch = 1010,
  kNotReadyToReboot = 1011,
  kConfirmWrongSlot = 1012,
  kHealthCheckFailing = 1013,
  kBadUpload = 1014,
  kNoSuchPackage = 1015,
  kPackageRefused = 1016,     // the package's pre-install script failed
  kActivationFailed = 1017,   // its post-install script failed
  kSwupdateUnreachable = 1018,
  kRebootFailed = 1019,
};

inline grpc::Status Fail(grpc::StatusCode c, ErrorCode code, const std::string& msg) {
  return grpc::Status(c, "[" + std::to_string(code) + "] " + msg);
}

}  // namespace zion::ota
