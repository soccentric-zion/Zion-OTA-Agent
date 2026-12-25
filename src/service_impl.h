#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "boot_control.h"
#include "event_bus.h"
#include "installer.h"
#include "live_value.h"
#include "package_store.h"
#include "state_reader.h"
#include "zion/ota/v1/ota.grpc.pb.h"

namespace zion::ota {

struct Deps {
  std::shared_ptr<const StateReader> reader;
  std::shared_ptr<LiveValue<v1::GetLayoutResponse>> layout;  // of `reader`; created if not given
  std::shared_ptr<PackageStore> store;
  std::shared_ptr<EventBus> bus;
  std::shared_ptr<BootControl> boot;
  std::shared_ptr<Installer> installer;
  std::string pubkey_path = "/etc/swupdate/swupdate-public.pem";
  unsigned default_reboot_delay = 2;
};

inline std::shared_ptr<LiveValue<v1::GetLayoutResponse>> MakeLiveLayout(std::shared_ptr<const StateReader> r) {
  return std::make_shared<LiveValue<v1::GetLayoutResponse>>("the slot state", [r] { return r->Layout(); });
}

class OtaServiceImpl final : public v1::Ota::Service {
 public:
  explicit OtaServiceImpl(Deps d)
      : d_(std::move(d)), info_("the device information", [r = d_.reader] { return r->Info(); }) {
    if (!d_.layout) d_.layout = MakeLiveLayout(d_.reader);
  }

  grpc::Status GetInfo(grpc::ServerContext*, const v1::GetInfoRequest*, v1::GetInfoResponse*) override;
  grpc::Status GetLayout(grpc::ServerContext*, const v1::GetLayoutRequest*, v1::GetLayoutResponse*) override;
  grpc::Status UploadPackage(grpc::ServerContext*, grpc::ServerReader<v1::UploadRequest>*, v1::UploadResponse*) override;
  grpc::Status GetUploadStatus(grpc::ServerContext*, const v1::UploadStatusRequest*, v1::UploadStatusResponse*) override;
  grpc::Status InspectPackage(grpc::ServerContext*, const v1::InspectRequest*, v1::InspectResponse*) override;
  grpc::Status StartInstall(grpc::ServerContext*, const v1::StartInstallRequest*, v1::StartInstallResponse*) override;
  grpc::Status WatchInstall(grpc::ServerContext*, const v1::WatchInstallRequest*, grpc::ServerWriter<v1::InstallEvent>*) override;
  grpc::Status CancelInstall(grpc::ServerContext*, const v1::CancelInstallRequest*, v1::CancelInstallResponse*) override;
  grpc::Status Reboot(grpc::ServerContext*, const v1::RebootRequest*, v1::RebootResponse*) override;
  grpc::Status ConfirmSlot(grpc::ServerContext*, const v1::ConfirmSlotRequest*, v1::ConfirmSlotResponse*) override;
  grpc::Status Rollback(grpc::ServerContext*, const v1::RollbackRequest*, v1::RollbackResponse*) override;
  grpc::Status DiscardPackage(grpc::ServerContext*, const v1::DiscardRequest*, v1::DiscardResponse*) override;

 private:
  // One upload at a time. The same upload_id takes over from its own stale stream (dropped tunnel);
  // another client only when the current one has sent nothing for a minute.
  bool AcquireUpload(const std::string& id, grpc::ServerContext* ctx);
  void ReleaseUpload();
  grpc::Status ReceivePackage(const v1::UploadHeader& header, grpc::ServerReader<v1::UploadRequest>* in,
                              v1::UploadResponse* out);

  Deps d_;
  LiveValue<v1::GetInfoResponse> info_;
  std::mutex up_mu_;
  std::condition_variable up_cv_;
  grpc::ServerContext* up_ctx_ = nullptr;  // the active upload
  std::string up_id_;
  std::chrono::steady_clock::time_point up_last_;
};

}  // namespace zion::ota
