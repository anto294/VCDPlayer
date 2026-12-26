#include "VcdStreamProtocol.h"

#include <mpv/stream_cb.h>

#include <exception>
#include <utility>

#include "../core/DiscStream.h"

namespace vcd {

// What mpv's callbacks get: a stream of its own for each file mpv opens
// (each with its own file handle or drive), so reads from different mpv
// threads don't contend over a shared one.
struct StreamCookie {
  StreamCookie(VcdStreamRegistry* owner, const DiscImage& image, int64_t lba, int64_t sectorCount,
               std::shared_ptr<std::atomic<bool>> brokenFlag)
      : registry(owner), stream(image, lba, sectorCount), broken(std::move(brokenFlag)) {}

  VcdStreamRegistry* registry;
  DiscStream stream;
  std::shared_ptr<std::atomic<bool>> broken;
};

namespace {

const char* const kProtocol = "vcdxa";
constexpr size_t kMaxStreams = 8;
constexpr size_t kMaxClosed = 4;

int64_t ReadCb(void* cookie, char* buf, uint64_t nbytes) {
  auto* c = static_cast<StreamCookie*>(cookie);
  int64_t n = 0;
  try {
    n = c->stream.read(buf, nbytes);
  } catch (const std::exception&) {
    n = -1;  // out of memory; a C++ exception can't cross into mpv
  }
  *c->broken = n < 0 && !c->stream.cancelled();
  return n;
}

int64_t SeekCb(void* cookie, int64_t offset) {
  return static_cast<StreamCookie*>(cookie)->stream.seek(offset) ? 0 : -1;
}

int64_t SizeCb(void* cookie) { return static_cast<StreamCookie*>(cookie)->stream.size(); }

// Called from another thread while a read may be going on: without it, a
// disc read that is stuck on a scratch would hold up stopping, skipping to
// the next item and quitting.
void CancelCb(void* cookie) { static_cast<StreamCookie*>(cookie)->stream.cancel(); }

void CloseCb(void* cookie) {
  auto* c = static_cast<StreamCookie*>(cookie);
  c->registry->close(c);
}

int OpenCb(void* registry, char* uri, mpv_stream_cb_info* info) {
  StreamCookie* cookie = static_cast<VcdStreamRegistry*>(registry)->open(uri);
  if (!cookie) return MPV_ERROR_LOADING_FAILED;
  info->cookie = cookie;
  info->read_fn = ReadCb;
  info->seek_fn = SeekCb;
  info->size_fn = SizeCb;
  info->close_fn = CloseCb;
  info->cancel_fn = CancelCb;
  return 0;
}

}  // namespace

VcdStreamRegistry::VcdStreamRegistry() = default;
VcdStreamRegistry::~VcdStreamRegistry() = default;

VcdStreamRegistry::Stream VcdStreamRegistry::registerStream(DiscImage image, int64_t lba, int64_t sectorCount) {
  const std::lock_guard<std::mutex> lock(mutex_);
  const int id = nextId_++;
  auto broken = std::make_shared<std::atomic<bool>>(false);
  streams_.emplace(id, StreamDef{std::move(image), lba, sectorCount, broken});
  if (streams_.size() > kMaxStreams) streams_.erase(streams_.begin());
  return Stream{std::string(kProtocol) + "://" + std::to_string(id), std::move(broken)};
}

void VcdStreamRegistry::installOn(mpv_handle* mpv) { mpv_stream_cb_add_ro(mpv, kProtocol, this, OpenCb); }

StreamCookie* VcdStreamRegistry::open(const std::string& uri) {
  try {
    StreamDef def;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      def = streams_.at(std::stoi(uri.substr(uri.rfind('/') + 1)));
    }
    // Outside the lock: opening a drive can take a while.
    return new StreamCookie(this, def.image, def.lba, def.sectorCount, def.broken);
  } catch (const std::exception&) {
    return nullptr;
  }
}

void VcdStreamRegistry::close(StreamCookie* cookie) {
  cookie->stream.close();
  const std::lock_guard<std::mutex> lock(mutex_);
  closed_.emplace_back(cookie);
  if (closed_.size() > kMaxClosed) closed_.pop_front();
}

}  // namespace vcd
