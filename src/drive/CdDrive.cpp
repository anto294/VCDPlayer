#include "CdDrive.h"

#include <cdio/cdio.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <memory>
#include <utility>

#include "Cdxa.h"
#include "DiscError.h"

namespace vcd {

namespace {

struct CdioCloser {
  void operator()(CdIo_t* p) const { cdio_destroy(p); }
};
using CdioHandle = std::unique_ptr<CdIo_t, CdioCloser>;

bool endsWithCue(const std::string& source) {
  if (source.size() < 4) return false;
  std::string ext = source.substr(source.size() - 4);
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  return ext == ".cue";
}

// The OS's drive driver for a device, the BIN/CUE one for a .cue (tests).
CdioHandle openSource(const std::string& source) {
  const bool cue = endsWithCue(source);
#ifdef _WIN32
  // libcdio finds a .cue's .bin by splitting the path at '/' only: with
  // Windows separators it would look for it in the current directory.
  std::string path = source;
  if (cue) std::replace(path.begin(), path.end(), '\\', '/');
#else
  const std::string& path = source;
#endif
  CdioHandle p(cdio_open(path.c_str(), cue ? DRIVER_BINCUE : DRIVER_DEVICE));
  if (!p) throw DiscError(DiscError::Code::DriveUnreadable, "Unable to open the drive " + source + ".");
  return p;
}

uint8_t toBcd(int64_t v) {
  const auto u = static_cast<unsigned>(v);
  return static_cast<uint8_t>(((u / 10U) << 4U) | (u % 10U));
}

// The disc's sectors through libcdio. Drives give a Mode 2 sector's
// subheader, payload and EDC (2336 bytes) but not its sync pattern and
// header, which carry nothing the core reads: those are rebuilt, so the
// core sees the same raw 2352-byte sectors as in a .bin.
class CdioSectorSource final : public SectorSource {
 public:
  explicit CdioSectorSource(std::string source) : source_(std::move(source)), cdio_(openSource(source_)) {}

  void read(int64_t lba, int64_t count, uint8_t* out) override {
    // Some drivers take a read of many sectors as many reads anyway; a
    // bounded chunk keeps the buffer small either way.
    constexpr int64_t kChunk = 16;
    constexpr int64_t kMode2Size = M2RAW_SECTOR_SIZE;  // 2336
    static_assert(kSyncHeaderSize + kMode2Size == kSectorSize);
    buffer_.resize(static_cast<size_t>(kChunk * kMode2Size));
    for (int64_t done = 0; done < count;) {
      const int64_t n = std::min(kChunk, count - done);
      if (cdio_read_mode2_sectors(cdio_.get(), buffer_.data(), static_cast<lsn_t>(lba + done), true,
                                  static_cast<uint32_t>(n)) != DRIVER_OP_SUCCESS) {
        throw DiscError(DiscError::Code::DriveUnreadable,
                        "Read error at sector " + std::to_string(lba + done) + " of " + source_ + ".");
      }
      for (int64_t i = 0; i < n; i++) {
        uint8_t* sector = out + (done + i) * kSectorSize;
        std::memset(sector, 0xff, 12);
        sector[0] = 0;
        sector[11] = 0;
        const int64_t abs = lba + done + i + 150;  // MSF counts the 2 s before LBA 0
        sector[12] = toBcd(abs / kFramesPerSecond / 60);
        sector[13] = toBcd(abs / kFramesPerSecond % 60);
        sector[14] = toBcd(abs % kFramesPerSecond);
        sector[15] = 2;  // Mode 2
        std::memcpy(sector + kSyncHeaderSize, buffer_.data() + i * kMode2Size, kMode2Size);
      }
      done += n;
    }
  }

 private:
  std::string source_;
  CdioHandle cdio_;
  std::vector<uint8_t> buffer_;
};

}  // namespace

std::vector<DriveInfo> listDrives() {
  std::vector<DriveInfo> drives;
  char** devices = cdio_get_devices(DRIVER_DEVICE);
  if (!devices) return drives;
  std::vector<std::string> seen;  // one drive can be listed by several names (/dev/cdrom, /dev/sr0)
  for (char** d = devices; *d; d++) {
    // Unix device paths only: on Windows, resolving "D:" means D:'s
    // current directory, which wakes the drive and names no device.
    std::string key = *d;
    if (key.front() == '/') {
      std::error_code ec;
      const std::filesystem::path real = std::filesystem::canonical(key, ec);
      if (!ec) key = real.string();
    }
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
    seen.push_back(key);

    DriveInfo info;
    info.device = *d;
    if (CdIo_t* p = cdio_open(*d, DRIVER_DEVICE)) {
      cdio_hwinfo_t hw{};
      if (cdio_get_hwinfo(p, &hw)) {
        std::string vendor(hw.psz_vendor);
        std::string model(hw.psz_model);
        auto trim = [](std::string& s) {
          while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        };
        trim(vendor);
        trim(model);
        info.model = vendor;
        if (!vendor.empty() && !model.empty()) info.model += ' ';
        info.model += model;
      }
      cdio_destroy(p);
    }
    drives.push_back(std::move(info));
  }
  cdio_free_device_list(devices);
  return drives;
}

LoadedDisc loadDiscFromDrive(const std::string& device) {
  Disc disc;
  DiscImage image;
  {
    const CdioHandle p = openSource(device);
    if (cdio_is_discmode_dvd(cdio_get_discmode(p.get()))) {
      throw DiscError(DiscError::Code::UnsupportedFormat, "The disc in " + device + " is a DVD.");
    }
    const track_t first = cdio_get_first_track_num(p.get());
    const track_t count = cdio_get_num_tracks(p.get());
    const lsn_t leadout = cdio_get_track_lsn(p.get(), CDIO_CDROM_LEADOUT_TRACK);
    if (first == CDIO_INVALID_TRACK || count == CDIO_INVALID_TRACK || count == 0 || leadout == CDIO_INVALID_LSN) {
      throw DiscError(DiscError::Code::NoDisc, "No readable table of contents in " + device + ".");
    }
    if (cdio_get_track_format(p.get(), first) == TRACK_FORMAT_AUDIO) {
      throw DiscError(DiscError::Code::NotVideoCd, "The disc in " + device + " is an audio CD.");
    }
    for (int t = first; t < first + count; t++) {
      Track track;
      track.number = t;
      track.mode =
          cdio_get_track_format(p.get(), static_cast<track_t>(t)) == TRACK_FORMAT_AUDIO ? "AUDIO" : "MODE2/2352";
      track.indices[1] = cdio_get_track_lsn(p.get(), static_cast<track_t>(t));
      disc.tracks.push_back(track);
    }
    image.regions.push_back(ImageRegion{0, 0, 0, leadout});
  }
  image.openDevice = [device]() -> std::unique_ptr<SectorSource> { return std::make_unique<CdioSectorSource>(device); };
  return loadDisc(std::move(disc), std::move(image));
}

}  // namespace vcd
