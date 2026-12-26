#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "Cdxa.h"
#include "DrivePatience.h"

namespace vcd {

// A video track or segment item as the MPEG program stream it holds: the
// Form2 payloads of its sectors, end to end, read on demand. It's what mpv
// plays (see ../mpv/VcdStreamProtocol.h).
//
// On a disc in a drive it also gets past damage: sectors that can't be read
// come out as zeros, which an MPEG decoder skips up to the next start code,
// so a scratch costs a glitch, as on a hardware player, not the rest of the
// item. An image file has no such thing: a read that fails there means the
// file is truncated or gone, and ends the stream. So does a drive with no
// disc in it any more, while one that's getting ready is waited for.
class DiscStream {
 public:
  // Opens the image's files, or its drive, for this stream alone. Throws
  // std::runtime_error if that fails.
  DiscStream(const DiscImage& image, int64_t lba, int64_t sectorCount);

  int64_t size() const { return totalBytes_; }

  // False if `offset` is outside the stream.
  bool seek(int64_t offset);

  // Reads up to `size` bytes from the current position on. Returns how many
  // (often fewer than asked for: see the .cpp), 0 at the end of the stream,
  // -1 if they can't be read or the stream was cancelled.
  int64_t read(char* buf, uint64_t size);

  // Makes a read() that is waiting for a drive return as soon as the
  // command in progress does, and any later one at once. Can be called from
  // any thread, unlike the rest.
  void cancel() { cancelled_ = true; }
  bool cancelled() const { return cancelled_; }

  // Closes the files or the drive; nothing but cancel() may follow.
  void close() { reader_.close(); }

 private:
  // The payloads of `count` sectors from the stream's sector `first` on.
  // False if they can't be read, or the stream was cancelled.
  bool readSectors(int64_t first, int64_t count, std::vector<uint8_t>* out);
  // CdxaReader::readForm2Range(), once the drive is ready.
  std::vector<uint8_t> readWhenReady(int64_t lba, int64_t count);

  CdxaReader reader_;
  int64_t lba_;
  int64_t totalBytes_;
  int64_t pos_ = 0;
  bool fromDrive_;
  std::atomic<bool> cancelled_{false};

  // Damaged stretch being read through, in sectors of this stream.
  int64_t damageStart_ = -1;  // where it starts, -1 = not in one
  int64_t nextTry_ = 0;       // sectors before this one aren't worth trying
  int64_t skip_ = 0;          // how many to pass over if the next try fails too; 0 = no damage around here
  int64_t goodInARow_ = 0;    // sectors read since the last that couldn't be

  DrivePatience patience_;
};

}  // namespace vcd
