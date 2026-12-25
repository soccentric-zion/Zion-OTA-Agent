// PackageStore: staging area for uploaded .swu files, with resumable uploads.
// Layout: <dir>/<id>.part while uploading, <dir>/<id>.swu when complete. id = 32 hex chars.
#pragma once
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "errors.h"
#include "zion/ota/v1/ota.pb.h"

namespace zion::ota {

class PackageStore {
 public:
  explicit PackageStore(std::string dir);

  const std::string& dir() const { return dir_; }
  static bool ValidId(const std::string& id);

  // Opens (or resumes) an upload. On success returns an fd opened for appending in *fd.
  // `free_bytes` is asked after older packages were removed.
  grpc::Status Begin(const v1::UploadHeader& h, const std::function<uint64_t()>& free_bytes, std::string* id,
                     uint64_t* received, int* fd);
  // Verifies size + sha256 and promotes <id>.part to <id>.swu.
  grpc::Status Finish(const std::string& id, uint64_t size, const std::string& sha256_hex);

  // Size of the partial upload, or whether the package is complete.
  bool Status(const std::string& id, uint64_t* received, bool* complete) const;
  std::string PackagePath(const std::string& id) const;  // "" unless complete
  void Discard(const std::string& id);
  void Pin(const std::string& id);   // protected from sweeping while installing
  void Unpin();
  void SweepExcept(const std::string& keep_id);

 private:
  std::string Part(const std::string& id) const { return dir_ + "/" + id + ".part"; }
  std::string Swu(const std::string& id) const { return dir_ + "/" + id + ".swu"; }

  std::string dir_;
  mutable std::mutex mu_;
  std::string pinned_;
  // The pinned package cannot change; its status is answered without the disk, or mu_.
  mutable std::mutex pin_mu_;
  std::string pin_id_;
  uint64_t pin_size_ = 0;
};

}  // namespace zion::ota
