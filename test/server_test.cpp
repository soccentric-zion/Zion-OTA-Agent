// End to end: the real gRPC service over a Unix socket, client in the same process.
#include <gtest/gtest.h>
#include <grpcpp/grpcpp.h>
#include <unistd.h>

#include "fake_probe.h"
#include "service_impl.h"

using namespace zion::ota;

TEST(Server, GetInfoAndLayoutOverUnixSocket) {
  char dir[] = "/tmp/zion-ota-testXXXXXX";
  ASSERT_NE(mkdtemp(dir), nullptr);
  const std::string sock = std::string(dir) + "/a.sock";

  auto reader = std::make_shared<const StateReader>(fakes::FakeProbe::Healthy(), "1.2.3");
  zion::ota::Deps d; d.reader = reader; d.store = std::make_shared<PackageStore>("/tmp/zion-ota-teststage"); d.bus = std::make_shared<EventBus>(); d.boot = std::make_shared<BootControl>("/nonexistent", false); d.installer = std::make_shared<Installer>(InstallerConfig{}, reader, d.store, d.bus, d.boot);
  OtaServiceImpl svc(d);
  grpc::ServerBuilder b;
  b.AddListeningPort("unix:" + sock, grpc::InsecureServerCredentials());
  b.RegisterService(&svc);
  auto server = b.BuildAndStart();
  ASSERT_TRUE(server);

  auto ch = grpc::CreateChannel("unix:" + sock, grpc::InsecureChannelCredentials());
  auto stub = v1::Ota::NewStub(ch);

  grpc::ClientContext c1;
  v1::GetInfoResponse info;
  ASSERT_TRUE(stub->GetInfo(&c1, v1::GetInfoRequest(), &info).ok());
  EXPECT_EQ(info.agent_version(), "1.2.3");

  grpc::ClientContext c2;
  v1::GetLayoutResponse lay;
  ASSERT_TRUE(stub->GetLayout(&c2, v1::GetLayoutRequest(), &lay).ok());
  EXPECT_TRUE(lay.slot_a().running());

  // Unknown package is refused with a stable error code.
  grpc::ClientContext c3;
  v1::StartInstallResponse si;
  auto st = stub->StartInstall(&c3, v1::StartInstallRequest(), &si);
  EXPECT_EQ(st.error_code(), grpc::StatusCode::NOT_FOUND);  // unknown package

  server->Shutdown();
  unlink(sock.c_str());
  rmdir(dir);
}
