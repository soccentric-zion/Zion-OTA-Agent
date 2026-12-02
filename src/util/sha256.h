#pragma once
#include <string>

namespace zion::ota {
// Hex SHA-256 of a file; "" on read error.
std::string Sha256File(const std::string& path);
}  // namespace zion::ota
