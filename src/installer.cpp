#include "installer.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <vector>

extern char** environ;

namespace zion::ota {
namespace {

std::string NewInstallId() {
  static std::atomic<unsigned> n{0};
  return "inst-" + std::to_string(::time(nullptr)) + "-" + std::to_string(n++);
}

int ConnectUnix(const std::string& path) {
  int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  if (path.size() >= sizeof a.sun_path) { ::close(fd); return -1; }
  std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { ::close(fd); return -1; }
  return fd;
}

bool Terminal(v1::InstallPhase p) {
  return p == v1::PHASE_DONE_AWAITING_REBOOT || p == v1::PHASE_FAILED || p == v1::PHASE_CANCELLED;
}

v1::Slot Other(v1::Slot s) { return s == v1::SLOT_A ? v1::SLOT_B : v1::SLOT_A; }

}  // namespace

Installer::Installer(InstallerConfig cfg, std::shared_ptr<const StateReader> reader,
                     std::shared_ptr<PackageStore> store, std::shared_ptr<EventBus> bus,
                     std::shared_ptr<BootControl> boot)
    : cfg_(std::move(cfg)), reader_(std::move(reader)), store_(std::move(store)),
      bus_(std::move(bus)), boot_(std::move(boot)) {}

Installer::~Installer() {
  cancel_ = true;
  if (int pid = child_.load()) ::kill(pid, SIGTERM);
  if (worker_.joinable()) worker_.join();
}

bool Installer::Active() const { std::lock_guard<std::mutex> l(mu_); return active_; }
v1::InstallPhase Installer::phase() const { std::lock_guard<std::mutex> l(mu_); return phase_; }
std::string Installer::install_id() const { std::lock_guard<std::mutex> l(mu_); return install_id_; }
bool Installer::Owns(const std::string& id) const {
  std::lock_guard<std::mutex> l(mu_);
  return !install_id_.empty() && (id.empty() || id == install_id_);
}

void Installer::SetPhase(v1::InstallPhase p) { std::lock_guard<std::mutex> l(mu_); phase_ = p; }

void Installer::Emit(v1::InstallPhase phase, uint32_t percent, const std::string& step,
                     uint32_t step_percent, const std::string& log, const std::string& error,
                     uint32_t code) {
  v1::InstallEvent e;
  e.set_phase(phase);
  e.set_percent(percent);
  e.set_step_name(step);
  e.set_step_percent(step_percent);
  e.set_log_line(log);
  e.set_error(error);
  e.set_error_code(code);
  SetPhase(phase);
  bus_->Append(std::move(e));
}

grpc::Status Installer::Start(const v1::StartInstallRequest& req, v1::StartInstallResponse* resp) {
  std::unique_lock<std::mutex> lk(mu_);
  if (active_)
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "another install is in progress");
  if (phase_ == v1::PHASE_DONE_AWAITING_REBOOT)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kInstallInProgress,
                "an install already finished and is waiting for a reboot");
  lk.unlock();

  const v1::GetLayoutResponse layout = reader_->Layout();
  const v1::SlotInfo* running = layout.slot_a().running() ? &layout.slot_a()
                              : layout.slot_b().running() ? &layout.slot_b() : nullptr;
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kStateChanged, layout.target_blocked_reason());
  if (running->health() == v1::SLOT_HEALTH_TRIAL)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kSlotInTrial, layout.target_blocked_reason());
  if (!req.expected_running_version().empty() && req.expected_running_version() != running->os_version())
    return Fail(grpc::StatusCode::ABORTED, kStateChanged,
                "device is now running " + running->os_version() + ", expected " + req.expected_running_version());
  v1::Slot target = req.target();
  if (target == v1::SLOT_UNSPECIFIED) target = Other(running->slot());
  if (target == running->slot())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kTargetIsRunning, "cannot install into the running slot");

  const std::string pkg = store_->PackagePath(req.package_id());
  if (pkg.empty())
    return Fail(grpc::StatusCode::NOT_FOUND, kNoSuchPackage, "no such staged package");

  const auto info = reader_->Info();
  const auto insp = InspectPackage(pkg, {cfg_.pubkey_path, info.hardware_revision(), running->os_version()});
  if (!insp.signature_valid())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kSignatureInvalid, insp.signature_detail());
  if (!insp.compatible())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kHardwareIncompatible, insp.compat_detail());
  if (!req.allow_downgrade() && !insp.package_version().empty() && !running->os_version().empty() &&
      CompareVersions(insp.package_version(), running->os_version()) < 0)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kDowngradeRefused,
                "package " + insp.package_version() + " is older than running " + running->os_version());

  lk.lock();
  if (active_)
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "another install is in progress");
  if (worker_.joinable()) worker_.join();  // previous worker has finished (active_ is false)
  install_id_ = NewInstallId();
  active_ = true;
  cancel_ = false;
  phase_ = v1::PHASE_VERIFYING;
  const std::string id = install_id_;
  store_->Pin(req.package_id());
  bus_->Reset();
  lk.unlock();

  Emit(v1::PHASE_VERIFYING, 0, "", 0, "package verified: version " + insp.package_version());
  worker_ = std::thread(&Installer::Run, this, pkg, id, target);
  resp->set_install_id(id);
  resp->set_target(target);
  return grpc::Status::OK;
}

grpc::Status Installer::Cancel(const std::string& id, std::string* detail, bool* cancelled) {
  std::lock_guard<std::mutex> l(mu_);
  *cancelled = false;
  if (!active_ || (!id.empty() && id != install_id_)) { *detail = "no matching install is running"; return grpc::Status::OK; }
  if (phase_ == v1::PHASE_WRITING_ROOTFS || phase_ == v1::PHASE_WRITING_BOOT || phase_ == v1::PHASE_FINALIZING) {
    *detail = "too late to cancel: the target slot is already being written";
    return grpc::Status::OK;
  }
  cancel_ = true;
  if (int pid = child_.load()) ::kill(pid, SIGTERM);
  *cancelled = true;
  *detail = "cancelling";
  return grpc::Status::OK;
}

void Installer::Run(std::string pkg, std::string id, v1::Slot target) {
  (void)id;
  auto finish = [&](v1::InstallPhase p, const std::string& err, uint32_t code) {
    Emit(p, p == v1::PHASE_DONE_AWAITING_REBOOT ? 100 : 0, "", 0, "", err, code);
    store_->Unpin();
    std::lock_guard<std::mutex> l(mu_);
    active_ = false;
  };

  // Connect to swupdate's progress socket first so no early message is missed.
  int prog = -1;
  for (int i = 0; i < 25 && prog < 0; ++i) {
    prog = ConnectUnix(cfg_.progress_socket);
    if (prog < 0) ::usleep(200 * 1000);
  }
  bool prog_ok = false;
  if (prog >= 0) {
    char ack[8];
    prog_ok = ::recv(prog, ack, sizeof ack, MSG_WAITALL) == sizeof ack && std::memcmp(ack + 4, "ACK", 3) == 0;
  }

  Emit(v1::PHASE_PREPARING, 0, "", 0, prog_ok ? "connected to swupdate progress" : "swupdate progress unavailable; using exit status only");

  int out[2];
  if (::pipe2(out, O_CLOEXEC) != 0) { finish(v1::PHASE_FAILED, "cannot create pipe", kSwupdateFailed); return; }
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, out[1], 1);
  posix_spawn_file_actions_adddup2(&fa, out[1], 2);
  std::vector<std::string> argv = {cfg_.swupdate_client, "-s", cfg_.ctrl_socket, "-g", cfg_.progress_socket, pkg};
  std::vector<char*> av;
  for (auto& a : argv) av.push_back(a.data());
  av.push_back(nullptr);
  pid_t pid = 0;
  int rc = posix_spawn(&pid, cfg_.swupdate_client.c_str(), &fa, nullptr, av.data(), environ);
  posix_spawn_file_actions_destroy(&fa);
  ::close(out[1]);
  if (rc != 0) {
    ::close(out[0]);
    if (prog >= 0) ::close(prog);
    finish(v1::PHASE_FAILED, "cannot start " + cfg_.swupdate_client, kSwupdateFailed);
    return;
  }
  child_ = pid;

  bool wrote_boot = false, saw_failure = false, saw_success = false, child_done = false, pipe_open = true;
  int exit_status = -1;
  std::string linebuf, fail_info;
  std::string pbuf;
  uint32_t last_pct = 0;

  auto handle_progress = [&](const SwProgressMsg& m) {
    v1::InstallPhase ph = phase();
    std::string hnd(m.hnd_name, strnlen(m.hnd_name, sizeof m.hnd_name));
    std::string img(m.cur_image, strnlen(m.cur_image, sizeof m.cur_image));
    std::string info(m.info, std::min<size_t>(strnlen(m.info, sizeof m.info), m.infolen ? m.infolen : sizeof m.info));
    uint32_t pct = m.nsteps ? std::min<uint32_t>(100, ((m.cur_step ? m.cur_step - 1 : 0) * 100 + m.cur_percent) / m.nsteps) : last_pct;
    if (m.status == SW_FAILURE) { saw_failure = true; fail_info = info; return; }
    if (m.status == SW_SUCCESS || m.status == SW_DONE) { saw_success = true; return; }
    if (m.status != SW_RUN && m.status != SW_PROGRESS && m.status != SW_START) return;
    if (hnd == "raw") ph = v1::PHASE_WRITING_ROOTFS;
    else if (hnd == "rawfile") { ph = v1::PHASE_WRITING_BOOT; wrote_boot = true; }
    else if (hnd == "shellscript") ph = (phase() >= v1::PHASE_WRITING_ROOTFS) ? v1::PHASE_FINALIZING : v1::PHASE_PREPARING;
    last_pct = std::max(last_pct, pct);
    Emit(ph, last_pct, img, m.cur_percent, "", "", 0);
  };

  while (!child_done || pipe_open) {
    pollfd fds[2] = {{pipe_open ? out[0] : -1, POLLIN, 0}, {prog_ok ? prog : -1, POLLIN, 0}};
    ::poll(fds, 2, 200);
    if (fds[0].revents & (POLLIN | POLLHUP)) {
      char b[4096];
      ssize_t n = ::read(out[0], b, sizeof b);
      if (n <= 0) { pipe_open = false; }
      else {
        linebuf.append(b, static_cast<size_t>(n));
        size_t nl;
        while ((nl = linebuf.find('\n')) != std::string::npos) {
          Emit(phase(), last_pct, "", 0, linebuf.substr(0, nl));
          linebuf.erase(0, nl + 1);
        }
      }
    }
    if (prog_ok && (fds[1].revents & (POLLIN | POLLHUP))) {
      char b[sizeof(SwProgressMsg)];
      ssize_t n = ::recv(prog, b, sizeof b, MSG_DONTWAIT);
      if (n == 0) { ::close(prog); prog = -1; prog_ok = false; }
      else if (n > 0) {
        pbuf.append(b, static_cast<size_t>(n));
        while (pbuf.size() >= sizeof(SwProgressMsg)) {
          SwProgressMsg m;
          std::memcpy(&m, pbuf.data(), sizeof m);
          pbuf.erase(0, sizeof m);
          handle_progress(m);
        }
      }
    }
    if (!child_done) {
      int st = 0;
      pid_t w = ::waitpid(pid, &st, WNOHANG);
      if (w == pid) {
        child_done = true;
        child_ = 0;
        exit_status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
      }
    }
  }
  ::close(out[0]);
  // Final drain of any progress still queued.
  if (prog_ok) {
    char b[sizeof(SwProgressMsg)];
    ssize_t n;
    while ((n = ::recv(prog, b, sizeof b, MSG_DONTWAIT)) > 0) {
      pbuf.append(b, static_cast<size_t>(n));
      while (pbuf.size() >= sizeof(SwProgressMsg)) {
        SwProgressMsg m;
        std::memcpy(&m, pbuf.data(), sizeof m);
        pbuf.erase(0, sizeof m);
        handle_progress(m);
      }
    }
  }
  if (prog >= 0) ::close(prog);

  if (cancel_) {
    if (wrote_boot || phase() >= v1::PHASE_WRITING_ROOTFS) boot_->RestoreKernel();
    finish(v1::PHASE_CANCELLED, "", 0);
    return;
  }
  const bool ok = exit_status == 0 && !saw_failure;
  if (!ok) {
    if (wrote_boot) boot_->RestoreKernel();  // the shared kernel/DTB must still boot the old slot
    std::string msg = !fail_info.empty() ? fail_info : "swupdate-client exited with status " + std::to_string(exit_status);
    finish(v1::PHASE_FAILED, msg, kSwupdateFailed);
    return;
  }
  // The post-install script must have armed the new slot; verify before reporting success.
  const auto after = reader_->Layout();
  const v1::SlotInfo& t = target == v1::SLOT_A ? after.slot_a() : after.slot_b();
  if (!t.next_boot() || !after.boot_state().upgrade_pending()) {
    boot_->RestoreKernel();
    finish(v1::PHASE_FAILED, "install finished but the new slot was not armed for boot", kSwupdateFailed);
    return;
  }
  (void)saw_success;
  finish(v1::PHASE_DONE_AWAITING_REBOOT, "", 0);
}

}  // namespace zion::ota
