// PackageInspector: checks a staged .swu WITHOUT installing it.
// A .swu is a cpio (newc) archive: sw-description, sw-description.sig, images, scripts.
// The signature check here is a pre-flight convenience; swupdate re-verifies at install time and
// remains the authoritative gate.
#pragma once
#include <string>
#include <vector>

#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

struct InspectInput {
  std::string pubkey_path;       // PEM public key
  std::string hardware_revision; // from swupdate.cfg identify (may be empty)
  std::string running_version;   // running os version (may be empty)
};

v1::InspectResponse InspectPackage(const std::string& swu_path, const InspectInput& in);

// Dotted numeric compare: <0, 0, >0. Non-numeric parts compare as text.
int CompareVersions(const std::string& a, const std::string& b);

// Exposed for tests.
struct CpioEntry { std::string name; uint64_t offset = 0; uint64_t size = 0; };
bool ReadCpio(const std::string& path, std::vector<CpioEntry>* out);

}  // namespace zion::ota
