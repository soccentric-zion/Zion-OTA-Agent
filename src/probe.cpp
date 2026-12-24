#include "probe.h"

#include <climits>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

namespace zion::ota {
namespace {

struct MountInfoLine {
  std::string majmin;
  std::string root;  // "/" unless this is a bind mount of a subdirectory
  std::string mountpoint;
  std::string fstype;
  std::string source;
};

std::string Basename(const std::string& p) {
  auto pos = p.rfind('/');
  return pos == std::string::npos ? p : p.substr(pos + 1);
}

class RealProbe final : public Probe {
 public:
  explicit RealProbe(std::string root) : root_(std::move(root)) {
    while (!root_.empty() && root_.back() == '/') root_.pop_back();
  }

  std::optional<std::string> ReadFile(const std::string& path) const override {
    std::ifstream f(Join(path), std::ios::binary);
    if (!f) return std::nullopt;
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
  }

  bool Exists(const std::string& path) const override {
    return access(Join(path).c_str(), F_OK) == 0;
  }

  // The GPT partition name comes first: it belongs to the partition, while the filesystem label is
  // replaced when swupdate writes a rootfs image over the slot.
  std::string LabelDevice(const std::string& label) const override {
    char buf[PATH_MAX];
    if (!realpath(Join("/dev/disk/by-partlabel/" + label).c_str(), buf) &&
        !realpath(Join("/dev/disk/by-label/" + label).c_str(), buf)) return "";
    std::string r = buf;
    if (!root_.empty() && r.compare(0, root_.size(), root_) == 0) r.erase(0, root_.size());
    return r;
  }

  std::string RootDevice() const override {
    for (const auto& m : MountInfo()) {
      if (m.mountpoint != "/") continue;
      if (m.source != "/dev/root") return m.source;
      // Kernel `root=` mounts show /dev/root; resolve through maj:min.
      char buf[PATH_MAX];
      if (realpath(Join("/sys/dev/block/" + m.majmin).c_str(), buf)) return "/dev/" + Basename(buf);
      return "";
    }
    return "";
  }

  std::optional<MountEntry> MountFor(const std::string& device) const override {
    for (const auto& m : MountInfo())
      if (m.source == device && m.root == "/") return MountEntry{m.mountpoint, m.fstype};
    return std::nullopt;
  }

  std::optional<FsUsage> Usage(const std::string& mountpoint) const override {
    struct statvfs s;
    if (statvfs(Join(mountpoint).c_str(), &s) != 0) return std::nullopt;
    FsUsage u;
    u.total = static_cast<uint64_t>(s.f_blocks) * s.f_frsize;
    u.avail = static_cast<uint64_t>(s.f_bavail) * s.f_frsize;
    u.used = u.total - static_cast<uint64_t>(s.f_bfree) * s.f_frsize;
    return u;
  }

  uint64_t BlockSizeBytes(const std::string& device) const override {
    auto s = ReadFile("/sys/class/block/" + Basename(device) + "/size");
    if (!s) return 0;
    return std::strtoull(s->c_str(), nullptr, 10) * 512ULL;
  }

 private:
  std::string Join(const std::string& p) const { return root_ + p; }

  // /proc/self/mountinfo: id parent maj:min root mountpoint opts [optional...] - fstype source super
  std::vector<MountInfoLine> MountInfo() const {
    std::vector<MountInfoLine> out;
    auto text = ReadFile("/proc/self/mountinfo");
    if (!text) return out;
    std::istringstream in(*text);
    std::string line;
    while (std::getline(in, line)) {
      std::istringstream ls(line);
      std::string id, parent, majmin, rootp, mp, opts, tok;
      if (!(ls >> id >> parent >> majmin >> rootp >> mp >> opts)) continue;
      while (ls >> tok && tok != "-") {}
      MountInfoLine m;
      m.majmin = majmin;
      m.root = rootp;
      m.mountpoint = mp;
      ls >> m.fstype >> m.source;
      out.push_back(std::move(m));
    }
    return out;
  }

  std::string root_;
};

}  // namespace

std::unique_ptr<Probe> MakeRealProbe(const std::string& root) {
  return std::make_unique<RealProbe>(root);
}

}  // namespace zion::ota
