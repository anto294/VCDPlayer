#pragma once

#include <mpv/client.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "../core/Cdxa.h"

namespace vcd {

struct StreamCookie;

// Registers a custom URI protocol ("vcdxa://<id>") on an mpv_handle that
// demuxes the Form2 sectors of a .bin file (or of a disc in a drive) on
// the fly, in place of a local HTTP server: mpv reads the MPEG-PS payload
// bytes of a track/segment item directly, via mpv_stream_cb_add_ro. The
// reading itself is DiscStream's.
//
// A single instance lives for the whole app lifetime (installOn() must be
// called only once), and has to outlive the mpv_handle: each registered
// stream carries its own disc image, so switching discs doesn't require
// reinstalling the protocol on mpv (mpv_stream_cb_add_ro doesn't allow a
// second registration of the same prefix on the same handle).
class VcdStreamRegistry {
 public:
  VcdStreamRegistry();
  ~VcdStreamRegistry();
  VcdStreamRegistry(const VcdStreamRegistry&) = delete;
  VcdStreamRegistry& operator=(const VcdStreamRegistry&) = delete;

  struct Stream {
    std::string uri;  // what to pass to `loadfile` ("vcdxa://<id>")
    // Whether the last read from it has failed, other than for being stopped.
    // For mpv, that's as good an end as any.
    std::shared_ptr<const std::atomic<bool>> broken;
  };
  // Registers a stream: disc image, ISO LBA and Form2 sector count. Good for
  // the file being loaded: only the last few streams are remembered.
  Stream registerStream(DiscImage image, int64_t lba, int64_t sectorCount);

  // Registers the "vcdxa" protocol on this mpv_handle. Must be called only
  // once, before any `loadfile` that uses a "vcdxa://" URI.
  void installOn(mpv_handle* mpv);

  // For the protocol's callbacks, called from mpv's threads. open() returns
  // nullptr if the stream isn't registered or can't be opened; whatever it
  // returns goes back to close().
  StreamCookie* open(const std::string& uri);
  void close(StreamCookie* cookie);

 private:
  struct StreamDef {
    DiscImage image;
    int64_t lba = 0;
    int64_t sectorCount = 0;
    std::shared_ptr<std::atomic<bool>> broken;
  };

  std::mutex mutex_;
  std::map<int, StreamDef> streams_;
  int nextId_ = 0;
  // Closed streams, the last few: mpv may still call cancel_fn, from
  // another thread, while it closes a stream (it drops the hook only after
  // close_fn has returned), so they can't be deleted right there.
  std::deque<std::unique_ptr<StreamCookie>> closed_;
};

}  // namespace vcd
