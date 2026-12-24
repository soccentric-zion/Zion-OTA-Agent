#pragma once
#include <string>

namespace zion::ota {
// "" when the file is missing or unreadable.
std::string ReadFileOrEmpty(const std::string& path);
// Replaces `path` so that a power cut leaves either the old or the new content: temporary file,
// fsync, rename, fsync of the directory.
bool WriteFileAtomic(const std::string& path, const std::string& data);
bool CopyFileAtomic(const std::string& from, const std::string& to);
// True when the file is gone afterwards.
bool RemoveFile(const std::string& path);
bool SyncDirOf(const std::string& path);
}  // namespace zion::ota
