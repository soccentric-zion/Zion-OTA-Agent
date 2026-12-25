#include "installer.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <iostream>
#include <vector>

#include "failure_reason.h"
#include "util/proc.h"

namespace zion::ota {
namespace {

std::string NewInstallId() {
  static std::atomic<unsigned> n{0};
  return "inst-" + std::to_string(::time(nullptr)) + "-" + std::to_string(n++);
}

}  // namespace

Installer::Installer(InstallerConfig cfg, std::shared_ptr<const StateReader> reader,
                     std::shared_ptr<PackageStore> store, std::shared_ptr<EventBus> bus,
                     std::shared_ptr<BootControl> boot, std::function<void()> before_end)
    : cfg_(std::move(cfg)), reader_(std::move(reader)), store_(std::move(store)),
      bus_(std::move(bus)), boot_(std::move(boot)), before_end_(std::move(before_end)) {}

Installer::~Installer() {
  stopping_ = true;  // leaves the journal in place: Recover() settles the install after the restart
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

grpc::Status Installer::Exclusive(const std::function<grpc::Status()>& fn) {
  std::unique_lock<std::mutex> l(mu_);
  if (active_) return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "an install is in progress");
  active_ = true;
  l.unlock();
  const grpc::Status st = fn();
  l.lock();
  active_ = false;
  if (st.ok() && phase_ == v1::PHASE_DONE_AWAITING_REBOOT) phase_ = v1::PHASE_IDLE;  // it was cancelled
  return st;
}

grpc::Status Installer::Check(const v1::StartInstallRequest& req, std::string* pkg, InstallJournal* j,
                              std::string* version) {
  const v1::GetLayoutResponse layout = reader_->Layout();
  const v1::SlotInfo* running = layout.slot_a().running() ? &layout.slot_a()
                              : layout.slot_b().running() ? &layout.slot_b() : nullptr;
  if (!running)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kStateChanged, layout.target_blocked_reason());
  if (running->health() == v1::SLOT_HEALTH_TRIAL)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kSlotInTrial, layout.target_blocked_reason());
  if (!running->next_boot())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kInstallInProgress, layout.target_blocked_reason());
  if (!req.expected_running_version().empty() && req.expected_running_version() != running->os_version())
    return Fail(grpc::StatusCode::ABORTED, kStateChanged,
                "device is now running " + running->os_version() + ", expected " + req.expected_running_version());
  j->target = req.target() == v1::SLOT_UNSPECIFIED ? OtherSlot(running->slot()) : req.target();
  if (j->target != OtherSlot(running->slot()))
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kTargetIsRunning, "cannot install into the running slot");

  *pkg = store_->PackagePath(req.package_id());
  if (pkg->empty())
    return Fail(grpc::StatusCode::NOT_FOUND, kNoSuchPackage, "no such staged package");

  const auto info = reader_->Info();
  const auto insp = InspectPackage(*pkg, {cfg_.pubkey_path, info.hardware_revision(), running->os_version()});
  if (!insp.signature_valid())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kSignatureInvalid, insp.signature_detail());
  if (!insp.compatible())
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kHardwareIncompatible, insp.compat_detail());
  if (!req.allow_downgrade()) {
    if (insp.package_version().empty() || running->os_version().empty())
      return Fail(grpc::StatusCode::FAILED_PRECONDITION, kDowngradeRefused,
                  "cannot rule out a downgrade: the package or the running system has no version");
    if (CompareVersions(insp.package_version(), running->os_version()) < 0)
      return Fail(grpc::StatusCode::FAILED_PRECONDITION, kDowngradeRefused,
                  "package " + insp.package_version() + " is older than running " + running->os_version());
  }
  *version = insp.package_version();
  return grpc::Status::OK;
}

grpc::Status Installer::Start(const v1::StartInstallRequest& req, v1::StartInstallResponse* resp) {
  {
    std::lock_guard<std::mutex> l(mu_);
    if (active_)
      return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "another install is in progress");
    active_ = true;  // from here on every other client is refused
  }
  store_->Pin(req.package_id());  // before the check, so the checked file is the installed one
  std::string pkg, version;
  InstallJournal j;
  j.install_id = NewInstallId();
  j.package_id = req.package_id();
  grpc::Status st;
  {
    auto boot = boot_->Lock();
    st = Check(req, &pkg, &j, &version);
    j.version = CleanText(version);  // one line
    if (st.ok()) st = boot_->BeginInstall(j);
  }
  if (!st.ok()) {
    store_->Unpin();
    std::lock_guard<std::mutex> l(mu_);
    active_ = false;
    return st;
  }
  if (worker_.joinable()) worker_.join();  // the previous worker has finished: active_ was false
  {
    std::lock_guard<std::mutex> l(mu_);
    install_id_ = j.install_id;
    cancel_ = false;
  }
  bus_->Reset();
  Emit(v1::PHASE_VERIFYING, 0, "", 0, "package verified: version " + version);
  resp->set_install_id(j.install_id);
  resp->set_target(j.target);
  worker_ = std::thread(&Installer::Run, this, pkg, j);
  return grpc::Status::OK;
}

grpc::Status Installer::Cancel(const std::string& id, std::string* detail, bool* cancelled) {
  std::lock_guard<std::mutex> l(mu_);
  *cancelled = false;
  if (!active_ || (!id.empty() && id != install_id_)) { *detail = "no matching install is running"; return grpc::Status::OK; }
  if (resuming_ || phase_ == v1::PHASE_WRITING_ROOTFS || phase_ == v1::PHASE_WRITING_BOOT || phase_ == v1::PHASE_FINALIZING) {
    *detail = "too late to cancel: the target slot is already being written";
    return grpc::Status::OK;
  }
  cancel_ = true;
  if (int pid = child_.load()) ::kill(pid, SIGTERM);
  *cancelled = true;
  *detail = "cancelling";
  return grpc::Status::OK;
}

void Installer::Finish(v1::InstallPhase p, const std::string& error, uint32_t code) {
  if (before_end_) before_end_();
  // Release the installer before the final event: a client may act on it at once.
  store_->Unpin();
  { std::lock_guard<std::mutex> l(mu_); active_ = false; resuming_ = false; phase_ = p; }
  if (!error.empty()) std::cerr << "zion-ota-agent: install failed: " << error << "\n";
  Emit(p, p == v1::PHASE_DONE_AWAITING_REBOOT ? 100 : 0, "", 0, "", error, code);
}

SwupdateState Installer::WaitForSwupdate() {
  int unreachable = 0;
  while (!stopping_) {
    const SwupdateState s = QuerySwupdate(cfg_.ctrl_socket);
    if (s == SwupdateState::kUnreachable ? ++unreachable >= 10 : s != SwupdateState::kBusy) return s;
    if (s == SwupdateState::kBusy) unreachable = 0;
    ::usleep(500 * 1000);
  }
  return SwupdateState::kBusy;
}

bool Installer::Armed(v1::Slot target) const {
  const auto l = reader_->Layout();
  const v1::SlotInfo& t = target == v1::SLOT_A ? l.slot_a() : l.slot_b();
  const auto st = boot_->StateFile();
  return t.next_boot() && !t.running() && l.boot_state().upgrade_pending() && st && st->slot == target &&
         !st->confirmed && !st->rollback;
}

void Installer::Undo(v1::Slot target, std::string* error) {
  auto boot = boot_->Lock();
  std::string problem;
  if (!boot_->Revert(OtherSlot(target), v1::SLOT_UNSPECIFIED, &problem) || !problem.empty())
    *error += (error->empty() ? "" : "; ") + problem;
}

void Installer::Recover() {
  auto boot = boot_->Lock();
  const auto layout = reader_->Layout();
  const v1::Slot running = layout.slot_a().running() ? v1::SLOT_A
                         : layout.slot_b().running() ? v1::SLOT_B : v1::SLOT_UNSPECIFIED;
  if (running == v1::SLOT_UNSPECIFIED) {
    std::cerr << "zion-ota-agent: ERROR: running slot unknown; updates cannot be confirmed or installed\n";
    return;
  }
  const auto st = boot_->StateFile();
  const auto j = boot_->Journal();
  std::string problem;
  if (j && j->boot_id == boot_->BootId() && !j->installed) {
    // Only the agent restarted. swupdate is a separate daemon and may still be writing.
    std::lock_guard<std::mutex> l(mu_);
    install_id_ = j->install_id;
    active_ = resuming_ = true;
    phase_ = v1::PHASE_PREPARING;
    store_->Pin(j->package_id);
    worker_ = std::thread(&Installer::ResumeInstall, this, *j);
    return;
  }
  if (j && j->target == running) {
    if (st && st->slot == running) {
      if (st->confirmed) boot_->ForgetInstall();  // a confirm was cut off after its decisive step
    } else {
      // Power failed inside post-install, after it had selected the slot.
      std::cerr << "zion-ota-agent: update was not armed completely; putting this slot on trial\n";
      boot_->ArmTrial(running);
    }
    return;
  }
  if (Armed(OtherSlot(running))) {
    std::lock_guard<std::mutex> l(mu_);
    if (j) install_id_ = j->install_id;
    phase_ = v1::PHASE_DONE_AWAITING_REBOOT;
    return;
  }
  const bool other_failed = (st && !st->confirmed && st->slot == OtherSlot(running)) || (j && j->installed);
  if (!j && !other_failed) return;
  // An install was interrupted, or the bootloader gave up on the new slot. Keep this one.
  std::cerr << "zion-ota-agent: " << (other_failed ? "the updated slot was rolled back" : "an install was interrupted")
            << "; cleaning up\n";
  boot_->Revert(running, other_failed ? OtherSlot(running) : v1::SLOT_UNSPECIFIED, &problem);
  if (!problem.empty()) std::cerr << "zion-ota-agent: ERROR: " << problem << "\n";
}

void Installer::ResumeInstall(InstallJournal j) {
  Emit(v1::PHASE_PREPARING, 0, "", 0, "the update agent restarted; waiting for swupdate to finish");
  const SwupdateState s = WaitForSwupdate();
  if (stopping_) return;
  if (s == SwupdateState::kIdleLastSucceeded && Armed(j.target)) {
    { auto boot = boot_->Lock(); boot_->MarkInstalled(); }
    store_->Unpin();
    store_->Discard(j.package_id);
    Finish(v1::PHASE_DONE_AWAITING_REBOOT, "", 0);
    return;
  }
  std::string error = "The update agent restarted during the install. Install the package again.";
  Undo(j.target, &error);
  Finish(v1::PHASE_FAILED, error, kSwupdateFailed);
}

void Installer::Run(std::string pkg, InstallJournal j) {
  auto fail = [&](std::string error, uint32_t code) {
    WaitForSwupdate();  // it may still be running after its client is gone
    if (stopping_) return;
    Undo(j.target, &error);
    if (cancel_) Finish(v1::PHASE_CANCELLED, "", 0);
    else Finish(v1::PHASE_FAILED, error, code);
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

  SwupdateNotices notices(cfg_.ctrl_socket);
  if (notices.fd() < 0) {
    if (prog >= 0) ::close(prog);
    fail("The update service (swupdate) does not answer.", kSwupdateUnreachable);
    return;
  }
  FailureReason reason;
  auto read_notices = [&] { for (const auto& n : notices.Read()) reason.Add(n); };

  int out[2];
  if (::pipe2(out, O_CLOEXEC) != 0) {
    if (prog >= 0) ::close(prog);
    fail("The agent could not start swupdate-client (no pipe).", kSwupdateFailed);
    return;
  }
  const int pid = Spawn({cfg_.swupdate_client, "-s", cfg_.ctrl_socket, "-g", cfg_.progress_socket, pkg}, out[1]);
  ::close(out[1]);
  if (pid < 0) {
    ::close(out[0]);
    if (prog >= 0) ::close(prog);
    fail("The agent could not start " + cfg_.swupdate_client + ".", kSwupdateFailed);
    return;
  }
  child_ = pid;
  if (cancel_ || stopping_) ::kill(pid, SIGTERM);  // asked for before there was a child

  bool saw_failure = false, child_done = false, pipe_open = true;
  int exit_status = -1;
  std::string linebuf;
  std::string pbuf;
  uint32_t last_pct = 0;

  auto handle_progress = [&](const SwProgressMsg& m) {
    v1::InstallPhase ph = phase();
    std::string hnd(m.hnd_name, strnlen(m.hnd_name, sizeof m.hnd_name));
    std::string img(m.cur_image, strnlen(m.cur_image, sizeof m.cur_image));
    uint32_t pct = m.nsteps ? std::min<uint32_t>(100, ((m.cur_step ? m.cur_step - 1 : 0) * 100 + m.cur_percent) / m.nsteps) : last_pct;
    if (m.status == SW_FAILURE) { saw_failure = true; return; }
    if (m.status == SW_SUCCESS || m.status == SW_DONE) return;
    if (m.status != SW_RUN && m.status != SW_PROGRESS && m.status != SW_START) return;
    if (hnd == "raw") ph = v1::PHASE_WRITING_ROOTFS;
    else if (hnd == "rawfile") ph = v1::PHASE_WRITING_BOOT;
    else if (hnd == "shellscript") ph = (phase() >= v1::PHASE_WRITING_ROOTFS) ? v1::PHASE_FINALIZING : v1::PHASE_PREPARING;
    last_pct = std::max(last_pct, pct);
    Emit(ph, last_pct, CleanText(img), m.cur_percent, "", "", 0);
  };

  while (!child_done || pipe_open) {
    pollfd fds[3] = {{pipe_open ? out[0] : -1, POLLIN, 0}, {prog_ok ? prog : -1, POLLIN, 0}, {notices.fd(), POLLIN, 0}};
    ::poll(fds, 3, 200);
    read_notices();
    if (fds[0].revents & (POLLIN | POLLHUP)) {
      char b[4096];
      ssize_t n = ::read(out[0], b, sizeof b);
      if (n <= 0) { if (n == 0 || errno != EINTR) pipe_open = false; }
      else {
        linebuf.append(b, static_cast<size_t>(n));
        size_t nl;
        while ((nl = linebuf.find('\n')) != std::string::npos) {
          Emit(phase(), last_pct, "", 0, CleanText(linebuf.substr(0, nl)));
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

  if (stopping_) return;

  if (cancel_ || exit_status != 0 || saw_failure) {
    read_notices();  // swupdate sends its errors before the result that ended the client
    const Failure f = reason.Result(exit_status);
    fail(f.text, f.code);
    return;
  }
  // The post-install script must have armed the new slot; verify before reporting success.
  if (!Armed(j.target)) {
    fail("The package was installed but did not select the new system for the next boot.", kActivationFailed);
    return;
  }
  { auto boot = boot_->Lock(); boot_->MarkInstalled(); }
  store_->Unpin();
  store_->Discard(j.package_id);  // written to the slot; do not keep its copy on /home
  Finish(v1::PHASE_DONE_AWAITING_REBOOT, "", 0);
}

}  // namespace zion::ota
