// zion-ota-agent — on-device OTA service (gRPC over a local Unix socket).
// Reached only through an SSH tunnel; it never listens on a network port.
#include <grp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <thread>

#include <grpcpp/grpcpp.h>

#include "auto_confirm.h"
#include "service_impl.h"
#include "state_reader.h"

#ifndef ZION_OTA_AGENT_VERSION
#define ZION_OTA_AGENT_VERSION "0.0.0"
#endif

namespace {

struct Args {
  std::string socket = "/run/zion-ota/agent.sock";
  std::string root;           // "" = real system; a directory = fake root (tests, development)
  std::string group = "zion-ota";
  std::string staging;                 // default <root>/home/zion-ota/staging
  std::string swupdate_client = "/usr/bin/swupdate-client";
  std::string ctrl_socket = "/tmp/sockinstctrl";
  std::string progress_socket = "/tmp/swupdateprog";
  std::string pubkey;                  // default <root>/etc/swupdate/swupdate-public.pem
  bool auto_confirm = false;           // decide about a slot on trial from /run/zion/health
  zion::ota::AutoConfirmConfig auto_cfg;
  bool no_commands = false;            // never run mount/fw_setenv/reboot (tests, development)
};

bool Parse(int argc, char** argv, Args* a) {
  for (int i = 1; i < argc; ++i) {
    std::string k = argv[i];
    auto val = [&](std::string* dst) {
      if (i + 1 >= argc) return false;
      *dst = argv[++i];
      return true;
    };
    if (k == "--socket") { if (!val(&a->socket)) return false; }
    else if (k == "--root") { if (!val(&a->root)) return false; }
    else if (k == "--group") { if (!val(&a->group)) return false; }
    else if (k == "--staging-dir") { if (!val(&a->staging)) return false; }
    else if (k == "--swupdate-client") { if (!val(&a->swupdate_client)) return false; }
    else if (k == "--swupdate-ctrl") { if (!val(&a->ctrl_socket)) return false; }
    else if (k == "--swupdate-progress") { if (!val(&a->progress_socket)) return false; }
    else if (k == "--pubkey") { if (!val(&a->pubkey)) return false; }
    else if (k == "--auto-confirm") { a->auto_confirm = true; }
    else if (k == "--auto-confirm-times") {  // for tests: seconds PASS,FAIL,DEADLINE
      std::string t;
      if (!val(&t) || std::sscanf(t.c_str(), "%lf,%lf,%lf", &a->auto_cfg.confirm_after, &a->auto_cfg.fail_after,
                                  &a->auto_cfg.deadline) != 3) return false;
    }
    else if (k == "--no-commands") { a->no_commands = true; }
    else if (k == "--version") { std::cout << ZION_OTA_AGENT_VERSION << "\n"; std::exit(0); }
    else { std::cerr << "usage: zion-ota-agent [--socket PATH] [--root DIR] [--group NAME] [--staging-dir DIR]\n"
                                  "         [--swupdate-client PATH] [--swupdate-ctrl PATH] [--swupdate-progress PATH]\n"
                                  "         [--pubkey PEM] [--auto-confirm] [--auto-confirm-times P,F,D] [--no-commands] [--version]\n"; return false; }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!Parse(argc, argv, &args)) return 2;

  // Block signals before any thread exists so only the waiter thread receives them.
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &set, nullptr);

  auto probe = std::shared_ptr<const zion::ota::Probe>(zion::ota::MakeRealProbe(args.root));
  auto reader = std::make_shared<const zion::ota::StateReader>(probe, ZION_OTA_AGENT_VERSION);
  const bool real = args.root.empty() && !args.no_commands;
  if (args.staging.empty()) args.staging = args.root + "/home/zion-ota/staging";
  if (args.pubkey.empty()) args.pubkey = args.root + "/etc/swupdate/swupdate-public.pem";
  zion::ota::Deps deps;
  deps.reader = reader;
  deps.layout = zion::ota::MakeLiveLayout(reader);
  deps.store = std::make_shared<zion::ota::PackageStore>(args.staging);
  deps.bus = std::make_shared<zion::ota::EventBus>();
  deps.boot = std::make_shared<zion::ota::BootControl>(args.root, real);
  deps.pubkey_path = args.pubkey;
  deps.installer = std::make_shared<zion::ota::Installer>(
      zion::ota::InstallerConfig{args.swupdate_client, args.ctrl_socket, args.progress_socket, args.pubkey},
      reader, deps.store, deps.bus, deps.boot, [l = deps.layout] { l->Refresh(); });
  deps.installer->Recover();
  deps.layout->Refresh();  // it may have changed the boot state
  zion::ota::OtaServiceImpl service(deps);

  if (args.socket.size() >= sizeof(sockaddr_un::sun_path)) {
    std::cerr << "zion-ota-agent: socket path too long (max " << sizeof(sockaddr_un::sun_path) - 1
              << " characters): " << args.socket << "\n";
    return 2;
  }
  ::unlink(args.socket.c_str());
  const mode_t old_umask = ::umask(0117);  // socket is created 0660
  grpc::ServerBuilder builder;
  builder.AddListeningPort("unix:" + args.socket, grpc::InsecureServerCredentials());
  builder.RegisterService(&service);
  std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
  ::umask(old_umask);
  if (!server) {
    std::cerr << "zion-ota-agent: cannot listen on " << args.socket << "\n";
    return 1;
  }
  if (struct group* g = ::getgrnam(args.group.c_str())) {
    if (::chown(args.socket.c_str(), static_cast<uid_t>(-1), g->gr_gid) != 0)
      std::perror("chown socket group");
  } else if (::geteuid() == 0) {
    std::cerr << "zion-ota-agent: group '" << args.group << "' not found; socket is root-only\n";
  }
  std::cerr << "zion-ota-agent " << ZION_OTA_AGENT_VERSION << " listening on " << args.socket << "\n";

  zion::ota::AutoConfirm auto_confirm(args.auto_cfg, args.root, reader, deps.boot);
  if (args.auto_confirm) auto_confirm.Start();

  std::atomic<bool> stopping{false};
  std::thread waiter([&] {
    // Poll so the thread also exits when the server stopped for another reason.
    const timespec tick{0, 200 * 1000 * 1000};
    while (!stopping.load()) {
      if (sigtimedwait(&set, nullptr, &tick) > 0) {
        // Do not wait for clients that watch or upload.
        server->Shutdown(std::chrono::system_clock::now() + std::chrono::seconds(2));
        return;
      }
    }
  });
  server->Wait();
  stopping = true;
  waiter.join();
  ::unlink(args.socket.c_str());
  return 0;
}
