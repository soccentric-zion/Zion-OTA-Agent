#include "boot_files.h"

#include <cstdlib>
#include <sstream>

namespace zion::ota {
namespace {

std::map<std::string, std::string> KeyValues(const std::string& text) {
  std::map<std::string, std::string> kv;
  std::istringstream in(text);
  std::string line;
  auto trim = [](std::string s) {
    const auto b = s.find_first_not_of(" \t\r");
    return b == std::string::npos ? std::string() : s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
  };
  while (std::getline(in, line)) {
    line = trim(line);
    const auto eq = line.find('=');
    if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
    kv[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
  }
  return kv;
}

v1::Slot ParseSlot(const std::string& s) {
  return s == "a" ? v1::SLOT_A : s == "b" ? v1::SLOT_B : v1::SLOT_UNSPECIFIED;
}
std::string SlotName(v1::Slot s) { return s == v1::SLOT_A ? "a" : s == v1::SLOT_B ? "b" : ""; }

constexpr const char* kSha = "sha256.";

}  // namespace

v1::Slot OtherSlot(v1::Slot s) {
  return s == v1::SLOT_A ? v1::SLOT_B : s == v1::SLOT_B ? v1::SLOT_A : v1::SLOT_UNSPECIFIED;
}

BootStateFile BootStateFile::Parse(const std::string& text) {
  auto kv = KeyValues(text);
  BootStateFile s;
  s.slot = ParseSlot(kv["slot"]);
  s.tries_remaining = static_cast<uint32_t>(std::strtoul(kv["tries_remaining"].c_str(), nullptr, 10));
  s.confirmed = kv["confirmed"] == "true";
  s.rollback = kv["rollback"] == "true";
  s.failed_slot = ParseSlot(kv["failed_slot"]);
  return s;
}

std::string BootStateFile::Format() const {
  std::string t = "slot=" + SlotName(slot) + "\ntries_remaining=" + std::to_string(tries_remaining) +
                  "\nconfirmed=" + (confirmed ? "true" : "false") + "\n";
  if (rollback) t += "rollback=true\n";
  if (failed_slot != v1::SLOT_UNSPECIFIED) t += "failed_slot=" + SlotName(failed_slot) + "\n";
  return t;
}

std::optional<InstallJournal> InstallJournal::Parse(const std::string& text) {
  auto kv = KeyValues(text);
  InstallJournal j;
  j.target = ParseSlot(kv["target"]);
  if (j.target == v1::SLOT_UNSPECIFIED) return std::nullopt;
  j.install_id = kv["install_id"];
  j.package_id = kv["package_id"];
  j.boot_id = kv["boot_id"];
  j.installed = kv["installed"] == "true";
  const std::string prefix = kSha;
  for (const auto& [k, v] : kv)
    if (k.compare(0, prefix.size(), prefix) == 0) j.sha256[k.substr(prefix.size())] = v;
  return j;
}

std::string InstallJournal::Format() const {
  std::string t = "install_id=" + install_id + "\npackage_id=" + package_id + "\nboot_id=" + boot_id +
                  "\ntarget=" + SlotName(target) + "\ninstalled=" + (installed ? "true" : "false") + "\n";
  for (const auto& [f, h] : sha256) t += kSha + f + "=" + h + "\n";
  return t;
}

}  // namespace zion::ota
