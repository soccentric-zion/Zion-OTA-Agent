#include "service_impl.h"

#include <unistd.h>

#include <chrono>

namespace zion::ota {

grpc::Status OtaServiceImpl::GetInfo(grpc::ServerContext*, const v1::GetInfoRequest*, v1::GetInfoResponse* out) {
  *out = d_.reader->Info();
  for (const char* c : {"upload-resume", "cancel", "rollback", "watch-resume"}) out->add_capabilities(c);
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::GetLayout(grpc::ServerContext*, const v1::GetLayoutRequest*, v1::GetLayoutResponse* out) {
  *out = d_.reader->Layout();
  out->set_install_phase(d_.installer->phase());
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::UploadPackage(grpc::ServerContext*, grpc::ServerReader<v1::UploadRequest>* in,
                                           v1::UploadResponse* out) {
  if (d_.installer->Active())
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "an install is in progress");
  v1::UploadRequest req;
  if (!in->Read(&req) || !req.has_header())
    return Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "first message must be the header");
  const v1::UploadHeader header = req.header();

  std::string id;
  uint64_t received = 0;
  int fd = -1;
  auto st = d_.store->Begin(header, d_.reader->StagingFreeBytes(), &id, &received, &fd);
  if (!st.ok()) return st;

  grpc::Status result = grpc::Status::OK;
  while (in->Read(&req)) {
    if (!req.has_chunk()) { result = Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "expected a chunk"); break; }
    const std::string& data = req.chunk().data();
    if (data.size() > (1u << 20)) { result = Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "chunk too large"); break; }
    if (received + data.size() > header.size_bytes()) { result = Fail(grpc::StatusCode::INVALID_ARGUMENT, kBadUpload, "more data than declared"); break; }
    size_t off = 0;
    while (off < data.size()) {
      ssize_t n = ::write(fd, data.data() + off, data.size() - off);
      if (n <= 0) { result = grpc::Status(grpc::StatusCode::INTERNAL, "write to staging failed"); break; }
      off += static_cast<size_t>(n);
    }
    if (!result.ok()) break;
    received += data.size();
  }
  ::fsync(fd);
  ::close(fd);
  if (!result.ok()) return result;
  if (received != header.size_bytes())  // client went away: keep the partial file so it can resume
    return Fail(grpc::StatusCode::CANCELLED, kBadUpload,
                "upload incomplete (" + std::to_string(received) + " of " + std::to_string(header.size_bytes()) + " bytes)");
  st = d_.store->Finish(id, header.size_bytes(), header.sha256());
  if (!st.ok()) return st;
  out->set_package_id(id);
  out->set_received_bytes(received);
  out->set_sha256_ok(!header.sha256().empty());
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::GetUploadStatus(grpc::ServerContext*, const v1::UploadStatusRequest* in,
                                             v1::UploadStatusResponse* out) {
  uint64_t n = 0;
  bool complete = false;
  const bool exists = d_.store->Status(in->upload_id(), &n, &complete);
  out->set_exists(exists);
  out->set_received_bytes(exists ? n : 0);
  out->set_complete(exists && complete);
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::InspectPackage(grpc::ServerContext*, const v1::InspectRequest* in, v1::InspectResponse* out) {
  const std::string path = d_.store->PackagePath(in->package_id());
  if (path.empty()) return Fail(grpc::StatusCode::NOT_FOUND, kNoSuchPackage, "no such staged package");
  const auto info = d_.reader->Info();
  const auto lay = d_.reader->Layout();
  const std::string running = lay.slot_a().running() ? lay.slot_a().os_version() : lay.slot_b().os_version();
  *out = zion::ota::InspectPackage(path, {d_.pubkey_path, info.hardware_revision(), running});
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::StartInstall(grpc::ServerContext*, const v1::StartInstallRequest* in, v1::StartInstallResponse* out) {
  return d_.installer->Start(*in, out);
}

grpc::Status OtaServiceImpl::WatchInstall(grpc::ServerContext* ctx, const v1::WatchInstallRequest* in,
                                          grpc::ServerWriter<v1::InstallEvent>* w) {
  if (!d_.installer->Owns(in->install_id()))
    return grpc::Status(grpc::StatusCode::NOT_FOUND, "no such install");
  uint64_t seq = in->from_sequence();
  while (!ctx->IsCancelled()) {
    for (const auto& e : d_.bus->WaitAfter(seq, std::chrono::milliseconds(500))) {
      if (!w->Write(e)) return grpc::Status::OK;
      seq = e.sequence();
      const auto p = e.phase();
      if (p == v1::PHASE_DONE_AWAITING_REBOOT || p == v1::PHASE_FAILED || p == v1::PHASE_CANCELLED)
        return grpc::Status::OK;
    }
  }
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::CancelInstall(grpc::ServerContext*, const v1::CancelInstallRequest* in, v1::CancelInstallResponse* out) {
  std::string detail;
  bool cancelled = false;
  auto st = d_.installer->Cancel(in->install_id(), &detail, &cancelled);
  out->set_cancelled(cancelled);
  out->set_detail(detail);
  return st;
}

grpc::Status OtaServiceImpl::Reboot(grpc::ServerContext*, const v1::RebootRequest*, v1::RebootResponse* out) {
  if (d_.installer->phase() != v1::PHASE_DONE_AWAITING_REBOOT)
    return Fail(grpc::StatusCode::FAILED_PRECONDITION, kNotReadyToReboot, "no finished install is waiting for a reboot");
  d_.boot->Reboot(d_.default_reboot_delay);
  out->set_scheduled(true);
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::ConfirmSlot(grpc::ServerContext*, const v1::ConfirmSlotRequest* in, v1::ConfirmSlotResponse* out) {
  std::string detail;
  auto st = d_.boot->Confirm(d_.reader->Layout(), in->slot(), in->force(), &detail);
  out->set_confirmed(st.ok());
  out->set_detail(detail);
  return st;
}

grpc::Status OtaServiceImpl::Rollback(grpc::ServerContext*, const v1::RollbackRequest*, v1::RollbackResponse* out) {
  if (d_.installer->Active())
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "an install is in progress");
  std::string detail;
  bool reboot = false;
  auto st = d_.boot->Rollback(d_.reader->Layout(), &detail, &reboot);
  if (!st.ok()) return st;
  out->set_detail(detail);
  if (reboot) d_.boot->Reboot(d_.default_reboot_delay);
  out->set_scheduled(reboot);
  return grpc::Status::OK;
}

grpc::Status OtaServiceImpl::DiscardPackage(grpc::ServerContext*, const v1::DiscardRequest* in, v1::DiscardResponse*) {
  if (d_.installer->Active())
    return Fail(grpc::StatusCode::ABORTED, kInstallInProgress, "an install is in progress");
  d_.store->Discard(in->package_id());
  return grpc::Status::OK;
}

}  // namespace zion::ota
