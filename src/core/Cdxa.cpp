#include "Cdxa.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <utility>

#include "DiscError.h"
#include "Utf8Path.h"

namespace vcd {

namespace {

// 64-bit fseek/ftell: needed for .bin files that can exceed 2GB.
int fseek64(FILE* fp, int64_t offset, int origin) {
#if defined(_WIN32)
  return _fseeki64(fp, offset, origin);
#else
  return fseeko(fp, static_cast<off_t>(offset), origin);
#endif
}

int64_t ftell64(FILE* fp) {
#if defined(_WIN32)
  return _ftelli64(fp);
#else
  return static_cast<int64_t>(ftello(fp));
#endif
}

}  // namespace

CdxaReader CdxaReader::open(const DiscImage& image) {
  CdxaReader reader;
  reader.regions_ = image.regions;
  if (image.openDevice) {
    reader.device_ = image.openDevice();
    return reader;
  }
  for (const std::string& path : image.files) {
#ifdef _WIN32
    FILE* fp = _wfopen(pathFromUtf8(path).c_str(), L"rb");
#else
    FILE* fp = std::fopen(pathFromUtf8(path).c_str(), "rb");
#endif
    if (!fp) {
      // The system's reason (not found, access denied, ...) goes in the
      // details. The reader's destructor closes the files already open.
      throw DiscError(DiscError::Code::BinUnreadable,
                      "Unable to open .bin file: " + path + " (" + std::strerror(errno) + ")");
    }
    reader.files_.push_back(fp);
  }
  return reader;
}

CdxaReader CdxaReader::open(const std::string& binPath) {
  CdxaReader reader = open(DiscImage{{binPath}, {}});
  FILE* fp = reader.files_.front();
  if (fseek64(fp, 0, SEEK_END) != 0)
    throw DiscError(DiscError::Code::BinUnreadable, "Unable to read the size of the .bin file: " + binPath);
  const int64_t bytes = ftell64(fp);
  if (fseek64(fp, 0, SEEK_SET) != 0) throw DiscError(DiscError::Code::BinUnreadable, "Seek failed in .bin file.");
  reader.regions_.push_back(ImageRegion{0, 0, 0, bytes > 0 ? bytes / kSectorSize : 0});
  return reader;
}

CdxaReader& CdxaReader::operator=(CdxaReader&& other) noexcept {
  if (this != &other) {
    close();
    files_ = std::move(other.files_);
    regions_ = std::move(other.regions_);
    device_ = std::move(other.device_);
    other.files_.clear();
  }
  return *this;
}

CdxaReader::~CdxaReader() { close(); }

void CdxaReader::close() {
  for (FILE* fp : files_) std::fclose(fp);
  files_.clear();
  device_.reset();
}

const ImageRegion& CdxaReader::regionFor(int64_t lba) const {
  // Last region starting at or before lba.
  auto it = std::upper_bound(regions_.begin(), regions_.end(), lba,
                             [](int64_t value, const ImageRegion& r) { return value < r.isoLba; });
  if (it != regions_.begin()) {
    --it;
    if (lba < it->isoLba + it->count) return *it;
  }
  throw DiscError(DiscError::Code::CorruptImage,
                  device_ ? "Read beyond the end of the disc (corrupt data on it)."
                          : "Read beyond the end of the .bin file (corrupt or truncated image).");
}

void CdxaReader::checkRange(int64_t lba, int64_t count) const {
  // lba/count are derived from LBAs and lengths stored on the disc itself,
  // so they're checked against what the image really stores before
  // anything gets allocated for them: a corrupt length can't turn into a
  // multi-GB allocation or a read past the end of the image.
  if (count < 0) throw DiscError(DiscError::Code::CorruptImage, "Negative sector count (corrupt image).");
  int64_t cur = lba;
  while (cur < lba + count) {
    const ImageRegion& r = regionFor(cur);
    cur = r.isoLba + r.count;
  }
}

void CdxaReader::readRaw(int64_t lba, int64_t count, uint8_t* out) {
  for (int64_t done = 0; done < count;) {
    const ImageRegion& r = regionFor(lba + done);
    const int64_t n = std::min(count - done, r.isoLba + r.count - (lba + done));
    uint8_t* const at = out + done * kSectorSize;
    if (device_) {
      device_->read(lba + done, n, at);
    } else {
      FILE* fp = files_.at(r.fileIndex);
      if (fseek64(fp, (r.fileLba + (lba + done - r.isoLba)) * kSectorSize, SEEK_SET) != 0) {
        throw DiscError(DiscError::Code::BinUnreadable, "Seek failed in .bin file.");
      }
      const size_t want = static_cast<size_t>(n) * kSectorSize;
      if (std::fread(at, 1, want, fp) != want) {
        throw DiscError(DiscError::Code::CorruptImage, "Incomplete read in .bin file.");
      }
    }
    done += n;
  }
}

void CdxaReader::readSectorRaw(int64_t lba, uint8_t* out) { readRaw(lba, 1, out); }

Subheader CdxaReader::subheader(const uint8_t* sectorBuf) {
  const uint8_t submode = sectorBuf[18];
  Subheader sh;
  sh.file = sectorBuf[16];
  sh.channel = sectorBuf[17];
  sh.submode = submode;
  sh.coding = sectorBuf[19];
  sh.isForm2 = submode & kSubmodeForm2;
  sh.isVideo = submode & kSubmodeVideo;
  sh.isAudio = submode & kSubmodeAudio;
  sh.isData = submode & kSubmodeData;
  sh.isTrigger = submode & kSubmodeTrigger;
  sh.isRealtime = submode & kSubmodeRealtime;
  sh.isEndOfRecord = submode & kSubmodeEor;
  sh.isEndOfFile = submode & kSubmodeEof;
  return sh;
}

const uint8_t* CdxaReader::payload(const uint8_t* sectorBuf, int* outSize) {
  const Subheader sh = subheader(sectorBuf);
  *outSize = sh.isForm2 ? kForm2DataSize : kForm1DataSize;
  return sectorBuf + kForm1DataOffset;
}

std::vector<uint8_t> CdxaReader::readPayloads(int64_t lba, int64_t count, int payloadSize) {
  // Before the allocation, which a corrupt count could make huge.
  checkRange(lba, count);
  std::vector<uint8_t> raw(static_cast<size_t>(count) * kSectorSize);
  readRaw(lba, count, raw.data());
  std::vector<uint8_t> out(static_cast<size_t>(count) * payloadSize);
  for (int64_t i = 0; i < count; i++) {
    std::memcpy(out.data() + i * payloadSize, raw.data() + i * kSectorSize + kForm1DataOffset, payloadSize);
  }
  return out;
}

std::vector<uint8_t> CdxaReader::readForm1Range(int64_t lba, int64_t count) {
  return readPayloads(lba, count, kForm1DataSize);
}

std::vector<uint8_t> CdxaReader::salvageForm1Range(int64_t lba, int64_t count, uint8_t fill) {
  try {
    return readForm1Range(lba, count);
  } catch (const DiscError& e) {
    if (e.code() != DiscError::Code::DriveUnreadable || count <= 1) throw;
  }
  // Each takes a drive seconds. After this many, some are passed over before
  // the next try, and more each time: a scratched LOT.VCD, which is 32 of
  // them, nearly always empty but for the first, isn't worth minutes.
  constexpr int kTriedOneByOne = 4;
  std::vector<uint8_t> out(static_cast<size_t>(count) * kForm1DataSize, fill);
  std::optional<DiscError> error;
  bool any = false;
  int errors = 0;
  int64_t skip = 1;
  for (int64_t i = 0; i < count; i++) {
    try {
      const std::vector<uint8_t> sector = readForm1Range(lba + i, 1);
      std::copy(sector.begin(), sector.end(), out.begin() + i * kForm1DataSize);
      any = true;
    } catch (const DiscError& e) {
      if (e.code() != DiscError::Code::DriveUnreadable) throw;
      error = e;
      if (++errors < kTriedOneByOne) continue;
      i += skip;
      skip = skip * 2 + 1;
    }
  }
  if (!any && error) throw DiscError(*error);
  return out;
}

std::vector<uint8_t> CdxaReader::readForm2Range(int64_t lba, int64_t count) {
  return readPayloads(lba, count, kForm2DataSize);
}

}  // namespace vcd
