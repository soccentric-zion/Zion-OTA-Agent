#include "package_store.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <fstream>

#include "util/sha256.h"

namespace zion::ota {
namespace {

bool FileSize(const std::string& p, uint64_t* out) {
  struct stat st;
  if (::stat(p.c_str(), &st) != 0) return false;
  *out = static_cast<uint64_t>(st.st_size);
  return true;
}

std::string NewId() {
  unsigned char b[16] = {0};
  std::ifstream r("/dev/urandom", std::ios::binary);
  r.read(reinterpret_cast<char*>(b), sizeof b);
  static const char* hex = "0123456789abcdef";
  std::string id;
  for (unsigned char c : b) { id += hex[c >> 4]; id += hex[c & 15]; }
  return id;
}

bool ValidSha(const std::string& s) {
  return s.empty() || (s.size() == 64 && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos);
}

}  // namespace

PackageStore::PackageStore(std::string dir) : dir_(std::move(dir)) {
  // mkdir -p
  for (size_t i = 1; i <= dir_.size(); ++i)
    if (i == dir_.size() || dir_[i] == '/') ::mkdir(dir_.substr(0, i).c_str(), 0750);
  // Drop orphaned partials from a previous run? No: they are what makes resume possible.
}

bool PackageStore::ValidId(const std::string& id) {
  if (id.size() != 32) return false;
  for (char c : id)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

grpc::Status PackageStore::Begin(const v1::UploadHeader& h, const std::function<uint64_t()>& free_bytes, std::string* id,
                                 uint64_t* received, int* fd) {
  std::lock_guard<std::mutex> l(mu_);
  if (h.size_bytes() == 0)
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "size_bytes is required");
  uint64_t have = 0;
  // The client may choose the upload_id (so it can resume after a dropped connection even if the
  // first attempt never returned). An unknown id with offset 0 starts a new upload under that id.
  const bool has_id = !h.upload_id().empty();
  if (has_id && !ValidId(h.upload_id()))
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "invalid upload_id");
  if (has_id && h.upload_id() == pinned_)
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "this package is being installed");
  if (!ValidSha(h.sha256()))
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "sha256 must be 64 hex digits");
  if (has_id && FileSize(Part(h.upload_id()), &have)) {
    *id = h.upload_id();
    if (have != h.resume_offset())
      return Fail(grpc::StatusCode::ABORTED, kBadUpload,
                  "resume offset mismatch (device has " + std::to_string(have) + " bytes)");
  } else if (has_id && h.resume_offset() != 0) {
    return Fail(grpc::StatusCode::NOT_FOUND, kBadUpload, "no partial upload to resume");
  } else {
    *id = has_id ? h.upload_id() : NewId();
    have = 0;
    SweepExcept(*id);  // single staged package: remove older ones (never the pinned one)
    ::unlink(Part(*id).c_str());
  }
  const uint64_t remaining = h.size_bytes() > have ? h.size_bytes() - have : 0;
  const uint64_t available = free_bytes();
  if (remaining > available || remaining / 10 > available - remaining)
    return Fail(grpc::StatusCode::RESOURCE_EXHAUSTED, kNoSpace,
                "not enough staging space: need " + std::to_string(remaining) + " bytes, have " +
                    std::to_string(available));
  *fd = ::open(Part(*id).c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
  if (*fd < 0)
    return grpc::Status(grpc::StatusCode::INTERNAL, "cannot open staging file");
  *received = have;
  return grpc::Status::OK;
}

grpc::Status PackageStore::Finish(const std::string& id, uint64_t size, const std::string& sha_hex) {
  std::string sha = sha_hex;
  for (char& c : sha) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::lock_guard<std::mutex> l(mu_);
  uint64_t have = 0;
  if (!FileSize(Part(id), &have))
    return Fail(grpc::StatusCode::NOT_FOUND, kBadUpload, "no upload in progress");
  if (have != size) {
    if (have > size) ::unlink(Part(id).c_str());  // cannot be completed any more
    return Fail(grpc::StatusCode::DATA_LOSS, kChecksumMismatch,
                "size mismatch: got " + std::to_string(have) + ", expected " + std::to_string(size));
  }
  if (!sha.empty() && Sha256File(Part(id)) != sha) {
    ::unlink(Part(id).c_str());
    return Fail(grpc::StatusCode::DATA_LOSS, kChecksumMismatch, "sha256 does not match");
  }
  if (::rename(Part(id).c_str(), Swu(id).c_str()) != 0)
    return grpc::Status(grpc::StatusCode::INTERNAL, "cannot finalize staged package");
  ::sync();
  return grpc::Status::OK;
}

bool PackageStore::Status(const std::string& id, uint64_t* received, bool* complete) const {
  if (!ValidId(id)) return false;
  {
    std::lock_guard<std::mutex> l(pin_mu_);
    if (id == pin_id_) { *received = pin_size_; *complete = true; return true; }
  }
  if (FileSize(Swu(id), received)) { *complete = true; return true; }
  *complete = false;
  return FileSize(Part(id), received);
}

std::string PackageStore::PackagePath(const std::string& id) const {
  if (!ValidId(id)) return "";
  uint64_t n;
  return FileSize(Swu(id), &n) ? Swu(id) : "";
}

void PackageStore::Discard(const std::string& id) {
  std::lock_guard<std::mutex> l(mu_);
  if (!ValidId(id) || id == pinned_) return;
  ::unlink(Part(id).c_str());
  ::unlink(Swu(id).c_str());
}

void PackageStore::Pin(const std::string& id) {
  { std::lock_guard<std::mutex> l(mu_); pinned_ = id; }
  uint64_t size = 0;
  if (!ValidId(id) || !FileSize(Swu(id), &size)) return;
  std::lock_guard<std::mutex> l(pin_mu_);
  pin_id_ = id;
  pin_size_ = size;
}

void PackageStore::Unpin() {
  { std::lock_guard<std::mutex> l(pin_mu_); pin_id_.clear(); }
  std::lock_guard<std::mutex> l(mu_);
  pinned_.clear();
}

void PackageStore::SweepExcept(const std::string& keep) {
  // Caller holds mu_ (Begin) or no concurrent access (tests).
  DIR* d = ::opendir(dir_.c_str());
  if (!d) return;
  while (dirent* e = ::readdir(d)) {
    std::string n = e->d_name;
    auto dot = n.rfind('.');
    if (dot == std::string::npos) continue;
    std::string id = n.substr(0, dot), ext = n.substr(dot);
    if (!ValidId(id) || (ext != ".part" && ext != ".swu")) continue;
    if (id == keep || id == pinned_) continue;
    ::unlink((dir_ + "/" + n).c_str());
  }
  ::closedir(d);
}

}  // namespace zion::ota
