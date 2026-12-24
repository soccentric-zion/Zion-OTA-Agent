#include "failure_reason.h"

namespace zion::ota {
namespace {

constexpr int kStarted = 1;  // RECOVERY_STATUS START
constexpr int kErrorLevel = 1;
constexpr size_t kMaxText = 300;

bool Has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

// "ERROR installer.c : install_images : 379 : text" -> function and text.
void Split(const std::string& msg, std::string* function, std::string* text) {
  *text = msg;
  if (msg.compare(0, 6, "ERROR ") != 0) return;
  const auto a = msg.find(" : ");
  const auto b = a == std::string::npos ? a : msg.find(" : ", a + 3);
  const auto c = b == std::string::npos ? b : msg.find(" : ", b + 3);
  if (c == std::string::npos) return;
  *function = msg.substr(a + 3, b - a - 3);
  *text = msg.substr(c + 3);
}

// Our scripts write "[name] ERROR: reason". Any other script: its last words.
std::string ScriptReason(const std::vector<std::string>& lines) {
  for (const auto& l : lines) {
    const auto p = l.find("ERROR:");
    if (p != std::string::npos && l.find_first_not_of(' ', p + 6) != std::string::npos)
      return l.substr(l.find_first_not_of(' ', p + 6));
  }
  return lines.empty() ? "the script gave no reason" : lines.back();
}

}  // namespace

std::string CleanText(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    const auto c = static_cast<unsigned char>(s[i]);
    const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    bool ok = n > 0 && i + n <= s.size();
    for (size_t k = 1; ok && k < n; ++k) ok = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
    if (ok && n >= 3) {  // overlong forms, surrogates, beyond U+10FFFF
      const auto d = static_cast<unsigned char>(s[i + 1]);
      ok = !((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90));
    }
    if (!ok) { out += '?'; ++i; continue; }
    if (n == 1 && (c < 0x20 || c == 0x7F)) out += ' ';
    else out.append(s, i, n);
    i += n;
  }
  const auto b = out.find_first_not_of(' ');
  return b == std::string::npos ? "" : out.substr(b, out.find_last_not_of(' ') - b + 1);
}

void FailureReason::Add(const SwupdateNotice& n) {
  if (n.status == kStarted) *this = FailureReason(true);
  if (!started_ || ended_) return;
  if (n.level != kErrorLevel) {
    // A script that succeeded may have written to stderr; that is not an error.
    if (Has(n.text, "command returned 0")) script_lines_.clear();
    return;
  }
  if (n.error != 0) { ended_ = true; return; }  // "Installation failed !", "Image invalid ..."
  std::string function, text;
  Split(CleanText(n.text), &function, &text);
  if (text.empty()) return;
  if (function == "read_lines_notify" || function == "__run_cmd") {
    if (script_lines_.size() < 200) script_lines_.push_back(text);
  } else if (cause_.empty()) {
    cause_ = text;
  }
}

Failure FailureReason::Result(int client_status) const {
  Failure f;
  std::string detail = cause_;
  if (Has(cause_, "preinstall scripts failed")) {
    f = {kPackageRefused, "The package's own checks refused the install: "};
    detail = ScriptReason(script_lines_);
  } else if (Has(cause_, "postinstall scripts failed")) {
    f = {kActivationFailed, "The new system was written but could not be activated: "};
    detail = ScriptReason(script_lines_);
  } else if (Has(cause_, "HASH mismatch") || Has(cause_, "CPIO") || Has(cause_, "cpio")) {
    f = {kChecksumMismatch, "The package is damaged: "};
  } else if (Has(cause_, "ignature") || Has(cause_, "erification")) {
    f = {kSignatureInvalid, "swupdate did not accept the package's signature: "};
  } else if (Has(cause_, "ompatible") || Has(cause_, "ardware")) {
    f = {kHardwareIncompatible, "The package is for different hardware: "};
  } else if (Has(cause_, "No space left") || Has(cause_, "ot enough free space")) {
    f = {kNoSpace, "There is not enough space on the device: "};
  } else if (!cause_.empty()) {
    f = {kSwupdateFailed, "swupdate could not install the package: "};
  } else if (!script_lines_.empty()) {
    f = {kSwupdateFailed, "A script of the package failed: "};
    detail = ScriptReason(script_lines_);
  } else {
    f = {kSwupdateFailed, "swupdate failed without giving a reason; see the swupdate log on the device"};
    detail = " (exit status " + std::to_string(client_status) + ")";
  }
  f.text = CleanText((f.text + detail).substr(0, kMaxText));
  return f;
}

}  // namespace zion::ota
