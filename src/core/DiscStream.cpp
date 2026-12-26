#include "DiscStream.h"

#include <algorithm>
#include <cstring>
#include <thread>

#include "DiscError.h"

namespace vcd {

namespace {

// How much a drive is asked for at once: a single command (see
// CdDrive.cpp), so that cancel() never waits for more than one.
constexpr int64_t kDriveSectorsPerRead = 16;

// A drive retries a sector it can't read for seconds before giving up, so
// trying every one of a damaged stretch could take minutes. The longer the
// damage goes on, the more sectors are passed over before the next try, up
// to kMaxSkip (under half a second of video)...
constexpr int64_t kMaxSkip = 32;
// ...until this many in a row have been read. A scratch that runs across the
// disc comes back with its every turn, 9 to 21 sectors...
constexpr int64_t kAllClear = 32;
// ...and past this much of it (10 seconds) the stream ends: there's nothing
// left to play here.
constexpr int64_t kMaxDamage = 750;

bool isScratch(const DiscError& e) { return e.code() == DiscError::Code::DriveUnreadable; }

}  // namespace

DiscStream::DiscStream(const DiscImage& image, int64_t lba, int64_t sectorCount)
    : reader_(CdxaReader::open(image)),
      lba_(lba),
      totalBytes_(std::max<int64_t>(0, sectorCount) * kForm2DataSize),
      fromDrive_(static_cast<bool>(image.openDevice)) {}

bool DiscStream::seek(int64_t offset) {
  if (offset < 0 || offset > totalBytes_) return false;
  if (offset != pos_) {
    damageStart_ = -1;
    nextTry_ = 0;
    skip_ = 0;
    goodInARow_ = 0;
  }
  pos_ = offset;
  return true;
}

int64_t DiscStream::read(char* buf, uint64_t size) {
  if (cancelled_) return -1;
  if (pos_ >= totalBytes_ || size == 0) return 0;
  const int64_t first = pos_ / kForm2DataSize;
  int64_t end = pos_ + static_cast<int64_t>(std::min<uint64_t>(size, static_cast<uint64_t>(totalBytes_ - pos_)));
  if (fromDrive_) end = std::min(end, (first + kDriveSectorsPerRead) * kForm2DataSize);
  // Stop where a sector ends, if the request reaches that far: the next
  // read then starts on a new sector instead of reading this one again,
  // which a drive would have to go back for.
  const int64_t sectorEnd = end / kForm2DataSize * kForm2DataSize;
  if (sectorEnd > pos_) end = sectorEnd;

  std::vector<uint8_t> data;
  const int64_t count = (end - 1) / kForm2DataSize - first + 1;
  if (!readSectors(first, count, &data)) {
    // The image may just end somewhere in there. Up to that point, it's good.
    if (fromDrive_ || count == 1 || !readSectors(first, 1, &data)) return -1;
    end = (first + 1) * kForm2DataSize;
  }
  std::memcpy(buf, data.data() + (pos_ - first * kForm2DataSize), static_cast<size_t>(end - pos_));
  const int64_t n = end - pos_;
  pos_ = end;
  return n;
}

std::vector<uint8_t> DiscStream::readWhenReady(int64_t lba, int64_t count) {
  patience_.begin();
  while (true) {
    try {
      std::vector<uint8_t> payloads = reader_.readForm2Range(lba, count);
      patience_.reset();
      return payloads;
    } catch (const DiscError& e) {
      if (!patience_.has(e.code()) || cancelled_) throw;
      std::this_thread::sleep_for(DrivePatience::kPause);
      if (cancelled_) throw;  // rather than have the drive read once more
    }
  }
}

bool DiscStream::readSectors(int64_t first, int64_t count, std::vector<uint8_t>* out) {
  if (skip_ == 0) {
    try {
      *out = readWhenReady(lba_ + first, count);
      return true;
    } catch (const DiscError& e) {
      if (!isScratch(e)) return false;
    }
  }

  // Sector by sector, leaving as zeros what can't be read.
  out->assign(static_cast<size_t>(count) * kForm2DataSize, 0);
  for (int64_t i = first; i < first + count; i++) {
    if (i < nextTry_) continue;
    if (cancelled_) return false;
    try {
      const std::vector<uint8_t> payload = readWhenReady(lba_ + i, 1);
      std::memcpy(out->data() + (i - first) * kForm2DataSize, payload.data(), kForm2DataSize);
      damageStart_ = -1;
      if (++goodInARow_ >= kAllClear) skip_ = 0;
    } catch (const DiscError& e) {
      if (!isScratch(e)) return false;
      goodInARow_ = 0;
      if (damageStart_ < 0) damageStart_ = i;
      if (i - damageStart_ >= kMaxDamage) return false;
      nextTry_ = i + 1 + skip_;
      skip_ = std::min(skip_ * 2 + 1, kMaxSkip);
    }
  }
  return true;
}

}  // namespace vcd
