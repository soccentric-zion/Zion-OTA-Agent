#include "package_store.h"

#include <gtest/gtest.h>

#include "fake_root.h"

using namespace zion::ota;

TEST(PackageStore, FreeSpaceCountsTheReplacedPackage) {
  fakes::FakeRoot r;
  PackageStore s(r.dir + "/home/s");
  const std::string old = "/home/s/" + std::string(32, 'a') + ".swu";
  r.Write(old, "previous package");
  v1::UploadHeader h;
  h.set_size_bytes(100);
  std::string id;
  uint64_t have = 0;
  int fd = -1;
  auto free_bytes = [&]() -> uint64_t { return r.Has(old) ? 50 : 1000; };
  ASSERT_TRUE(s.Begin(h, free_bytes, &id, &have, &fd).ok());
  ::close(fd);
  h.set_size_bytes(UINT64_MAX);  // must not wrap around
  EXPECT_FALSE(s.Begin(h, free_bytes, &id, &have, &fd).ok());
}

TEST(PackageStore, PinnedPackageIsNeitherReplacedNorRemoved) {
  fakes::FakeRoot r;
  PackageStore s(r.dir + "/home/s");
  const std::string id(32, 'a');
  r.Write("/home/s/" + id + ".swu", "installing");
  s.Pin(id);
  v1::UploadHeader h;
  h.set_size_bytes(1);
  h.set_upload_id(id);
  std::string out;
  uint64_t have;
  int fd = -1;
  EXPECT_FALSE(s.Begin(h, [] { return uint64_t{1000}; }, &out, &have, &fd).ok());
  s.Discard(id);
  EXPECT_NE(s.PackagePath(id), "");
}
