#include "package_inspector.h"

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <regex>
#include <sstream>

namespace zion::ota {
namespace {

uint64_t Align4(uint64_t v) { return (v + 3) & ~uint64_t{3}; }

bool Hex8(const char* p, uint64_t* out) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    char c = p[i];
    int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
          : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
    if (d < 0) return false;
    v = v * 16 + static_cast<uint64_t>(d);
  }
  *out = v;
  return true;
}

bool ReadAt(std::ifstream& f, uint64_t off, uint64_t n, std::string* out) {
  out->assign(n, '\0');
  f.clear();
  f.seekg(static_cast<std::streamoff>(off));
  f.read(out->data(), static_cast<std::streamsize>(n));
  return static_cast<uint64_t>(f.gcount()) == n;
}

std::string StripComments(std::string s) {
  for (;;) {
    auto a = s.find("/*");
    if (a == std::string::npos) break;
    auto b = s.find("*/", a + 2);
    s.erase(a, b == std::string::npos ? std::string::npos : b + 2 - a);
  }
  return s;
}

bool VerifyRsaSha256(const std::string& pem_path, const std::string& data, const std::string& sig,
                     std::string* detail) {
  std::unique_ptr<FILE, int (*)(FILE*)> f(std::fopen(pem_path.c_str(), "r"), std::fclose);
  if (!f) { *detail = "public key not found: " + pem_path; return false; }
  std::unique_ptr<EVP_PKEY, void (*)(EVP_PKEY*)> key(PEM_read_PUBKEY(f.get(), nullptr, nullptr, nullptr),
                                                      EVP_PKEY_free);
  if (!key) { *detail = "cannot parse public key"; return false; }
  std::unique_ptr<EVP_MD_CTX, void (*)(EVP_MD_CTX*)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key.get()) != 1) {
    *detail = "verify init failed"; return false;
  }
  int rc = EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(sig.data()), sig.size(),
                            reinterpret_cast<const unsigned char*>(data.data()), data.size());
  if (rc == 1) { *detail = "RSA-SHA256 signature valid"; return true; }
  *detail = "signature does not match the device key";
  return false;
}

}  // namespace

int CompareVersions(const std::string& a, const std::string& b) {
  auto split = [](const std::string& s) {
    std::vector<std::string> parts;
    std::string cur;
    for (char c : s) {
      if (c == '.' || c == '-' || c == '+' || c == '_') { parts.push_back(cur); cur.clear(); }
      else cur += c;
    }
    parts.push_back(cur);
    return parts;
  };
  auto pa = split(a), pb = split(b);
  for (size_t i = 0; i < std::max(pa.size(), pb.size()); ++i) {
    std::string x = i < pa.size() ? pa[i] : "0", y = i < pb.size() ? pb[i] : "0";
    char *ex, *ey;
    long nx = std::strtol(x.c_str(), &ex, 10), ny = std::strtol(y.c_str(), &ey, 10);
    if (*ex == 0 && *ey == 0 && !x.empty() && !y.empty()) {
      if (nx != ny) return nx < ny ? -1 : 1;
    } else if (x != y) {
      return x < y ? -1 : 1;
    }
  }
  return 0;
}

bool ReadCpio(const std::string& path, std::vector<CpioEntry>* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const uint64_t total = static_cast<uint64_t>(f.tellg());
  uint64_t off = 0;
  while (off + 110 <= total) {
    std::string h;
    if (!ReadAt(f, off, 110, &h) || h.compare(0, 6, "070701") != 0) return false;
    uint64_t filesize = 0, namesize = 0;
    if (!Hex8(h.data() + 6 + 6 * 8, &filesize) || !Hex8(h.data() + 6 + 11 * 8, &namesize)) return false;
    if (namesize == 0 || namesize > 4096) return false;
    std::string name;
    if (!ReadAt(f, off + 110, namesize, &name)) return false;
    if (!name.empty() && name.back() == '\0') name.pop_back();
    const uint64_t data_off = off + Align4(110 + namesize);
    if (name == "TRAILER!!!") return true;
    if (data_off + filesize > total) return false;
    out->push_back({name, data_off, filesize});
    off = Align4(data_off + filesize);
  }
  return false;  // no trailer
}

v1::InspectResponse InspectPackage(const std::string& swu_path, const InspectInput& in) {
  v1::InspectResponse r;
  std::vector<CpioEntry> entries;
  if (!ReadCpio(swu_path, &entries)) {
    r.set_signature_detail("not a valid .swu (cpio) archive");
    r.add_warnings("package could not be parsed");
    return r;
  }
  std::ifstream f(swu_path, std::ios::binary);
  std::string desc, sig;
  const CpioEntry *de = nullptr, *se = nullptr;
  for (const auto& e : entries) {
    if (e.name == "sw-description") de = &e;
    else if (e.name == "sw-description.sig") se = &e;
    else if (e.name != "." ) { r.add_images(e.name); r.set_installed_size_bytes(r.installed_size_bytes() + e.size); }
  }
  if (!de) { r.set_signature_detail("sw-description missing"); return r; }
  ReadAt(f, de->offset, de->size, &desc);

  if (!se) {
    r.set_signature_valid(false);
    r.set_signature_detail("package is unsigned (sw-description.sig missing)");
  } else {
    ReadAt(f, se->offset, se->size, &sig);
    std::string detail;
    r.set_signature_valid(VerifyRsaSha256(in.pubkey_path, desc, sig, &detail));
    r.set_signature_detail(detail);
  }

  const std::string text = StripComments(desc);
  std::smatch m;
  if (std::regex_search(text, m, std::regex(R"(version\s*=\s*\"([^\"]*)\")"))) r.set_package_version(m[1]);
  std::smatch hm;
  if (std::regex_search(text, hm, std::regex(R"(hardware-compatibility\s*=\s*\[([^\]]*)\])"))) {
    const std::string list = hm[1];
    const std::regex quoted(R"(\"([^\"]*)\")");
    for (std::sregex_iterator it(list.begin(), list.end(), quoted), end; it != end; ++it)
      r.add_hardware_compat((*it)[1]);
  }

  if (in.hardware_revision.empty()) {
    r.set_compatible(false);
    r.set_compat_detail("this device has no hardware revision (/etc/hwrevision); cannot tell whether the package fits");
  } else {
    bool ok = false;
    for (const auto& c : r.hardware_compat()) ok = ok || c == in.hardware_revision;
    r.set_compatible(ok);
    r.set_compat_detail("matches hardware revision " + in.hardware_revision);
    if (!ok) {
      std::string supported;
      for (const auto& c : r.hardware_compat()) supported += (supported.empty() ? "" : ", ") + c;
      r.set_compat_detail("package supports [" + supported + "], device is " + in.hardware_revision);
    }
  }

  if (!in.running_version.empty() && !r.package_version().empty()) {
    int c = CompareVersions(r.package_version(), in.running_version);
    if (c < 0) r.add_warnings("downgrade: package " + r.package_version() + " is older than running " + in.running_version);
    else if (c == 0) r.add_warnings("same version as the running system (" + in.running_version + ")");
  }
  return r;
}

}  // namespace zion::ota
