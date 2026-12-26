#include "CdDrive.h"

#include <cdio/cdio.h>
#include <cdio/memory.h>
#include <cdio/mmc.h>
#include <cdio/mmc_ll_cmds.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>

#include "Cdxa.h"
#include "DiscError.h"
#include "DrivePatience.h"

#ifdef __APPLE__
#include <IOKit/storage/IOCDMediaBSDClient.h>
#include <IOKit/storage/IOCDTypes.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace vcd {

namespace {

// libcdio's own limit for one READ CD command (see mmc_read_cd()).
constexpr int64_t kSectorsPerCommand = 16;

struct CdioCloser {
  void operator()(CdIo_t* p) const { cdio_destroy(p); }
};
using CdioHandle = std::unique_ptr<CdIo_t, CdioCloser>;

// libcdio sets itself up on first use, without a lock; mpv opens streams on
// threads of its own.
void initCdio() {
  static std::once_flag once;
  std::call_once(once, []() { cdio_init(); });
}

bool isCueSheet(const std::string& source) {
  if (source.size() < 4) return false;
  std::string ext = source.substr(source.size() - 4);
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
  return ext == ".cue";
}

// The OS's drive driver for a device, the BIN/CUE one for a .cue (tests).
CdioHandle openSource(const std::string& source) {
  initCdio();
  const bool cue = isCueSheet(source);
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

// Whether the disc in the drive is something other than a CD, going by the
// drive's current MMC profile (0x08-0x0A for a CD, higher for DVDs and the
// rest, 0 for no disc). Not by libcdio's cdio_get_discmode(): on Windows it
// takes every CD for a DVD, because its commands report success even when
// the drive refuses them (here "read the DVD structure").
bool isNotACd(const CdIo_t* p) {
  uint8_t header[8] = {};
  if (mmc_get_configuration(p, header, sizeof(header), CDIO_MMC_GET_CONF_NAMED_FEATURE, 0, 0) != DRIVER_OP_SUCCESS) {
    return false;  // an older drive, or an image
  }
  const unsigned profile = static_cast<unsigned>(header[6]) << 8U | header[7];
  return profile >= CDIO_MMC_FEATURE_PROF_DVD_ROM && profile != CDIO_MMC_FEATURE_PROF_NON_CONFORM;
}

// Why the last command failed, by the drive's own account: its sense key,
// and additional sense code and qualifier. All 0 if it gave none.
struct Sense {
  unsigned key = 0, asc = 0, ascq = 0;
};
Sense lastSense(const CdIo_t* p) {
  Sense s;
  cdio_mmc_request_sense_t* raw = nullptr;
  const int size = mmc_last_cmd_sense(p, &raw);
  if (raw && size > static_cast<int>(offsetof(cdio_mmc_request_sense_t, ascq))) {
    s = Sense{raw->sense_key, raw->asc, raw->ascq};
  }
  cdio_free(raw);
  return s;
}

DiscError::Code errorCode(const Sense& sense) {
  if (sense.key != CDIO_MMC_SENSE_KEY_NOT_READY) return DiscError::Code::DriveUnreadable;
  switch (sense.asc) {
    case 0x3a:  // "medium not present"
      return DiscError::Code::NoDisc;
    case 0x30:  // "incompatible medium installed": it never will be
      return DiscError::Code::WrongKindOfDisc;
    default:
      // One of the several ways there are to say that it isn't ready: becoming
      // so (04/01) for most, but also for no given reason (04/00), or because
      // it has yet to be started.
      return DiscError::Code::DriveNotReady;
  }
}

bool hasTableOfContents(const CdIo_t* p) {
  const track_t count = cdio_get_num_tracks(p);
  return cdio_get_first_track_num(p) != CDIO_INVALID_TRACK && count != CDIO_INVALID_TRACK && count != 0 &&
         cdio_get_track_lsn(p, CDIO_CDROM_LEADOUT_TRACK) != CDIO_INVALID_LSN;
}

// The CD in a drive, to ask for its tracks. The disc may only just have been
// put in, so the drive is waited for, like when it's read.
CdioHandle openDisc(const std::string& device, const std::atomic<bool>* cancelled) {
  DrivePatience patience;
  while (true) {
    CdioHandle p = openSource(device);
    // Asked first, a drive answers at once. The table of contents would wait
    // inside of the system, up to 20 seconds on Linux, deaf to `cancelled`.
    mmc_test_unit_ready(p.get(), 0);
    Sense sense = lastSense(p.get());
    // First it may only say that there's another disc in it, or that it has
    // been reset: not whether it's ready.
    for (int retries = 3; sense.key == CDIO_MMC_SENSE_KEY_UNIT_ATTENTION && retries > 0; retries--) {
      mmc_test_unit_ready(p.get(), 0);
      sense = lastSense(p.get());
    }
    auto why = DiscError::Code::NoDisc;
    if (sense.key == CDIO_MMC_SENSE_KEY_NOT_READY) {
      why = errorCode(sense);
    } else if (isNotACd(p.get())) {
      throw DiscError(DiscError::Code::NotVideoCd, "The disc in " + device + " isn't a CD (a DVD, perhaps).");
    } else if (hasTableOfContents(p.get())) {
      return p;
    }
    if (!patience.has(why) || (cancelled && *cancelled)) {
      throw DiscError(why, "No readable table of contents in " + device + ".");
    }
    std::this_thread::sleep_for(DrivePatience::kPause);
  }
}

bool isAudioCd(const CdIo_t* p) {
  const track_t first = cdio_get_first_track_num(p);
  return first != CDIO_INVALID_TRACK && cdio_get_track_format(p, first) == TRACK_FORMAT_AUDIO;
}

uint8_t toBcd(int64_t v) {
  const auto u = static_cast<unsigned>(v);
  return static_cast<uint8_t>(((u / 10U) << 4U) | (u % 10U));
}

// The sectors of a disc in a drive (or of an image, in the tests), raw: all
// 2352 bytes of each, the same as in a .bin.
class CdioSectorSource final : public SectorSource {
 public:
  CdioSectorSource(std::string source, std::shared_ptr<const std::atomic<bool>> cancelled)
      : source_(std::move(source)), cancelled_(std::move(cancelled)), isImage_(isCueSheet(source_)) {
#ifdef __APPLE__
    if (!isImage_) {
      fd_ = ::open(source_.c_str(), O_RDONLY | O_NONBLOCK);
      if (fd_ < 0) throw DiscError(DiscError::Code::DriveUnreadable, "Unable to open the drive " + source_ + ".");
      return;
    }
#endif
    cdio_ = openSource(source_);
  }

#ifdef __APPLE__
  ~CdioSectorSource() override {
    if (fd_ >= 0) ::close(fd_);
  }
#endif

  void read(int64_t lba, int64_t count, uint8_t* out) override {
    for (int64_t done = 0; done < count;) {
      if (cancelled_ && *cancelled_) throw DiscError(DiscError::Code::DriveUnreadable, "Reading was cancelled.");
      const int64_t n = std::min(kSectorsPerCommand, count - done);
      uint8_t* const at = out + done * kSectorSize;
      const auto readNow = [&]() { return isImage_ ? readImage(lba + done, n, at) : readDrive(lba + done, n, at); };
      bool ok = readNow();
      // After a reset, or once it has got ready, a drive says so instead of
      // doing what it was asked, and just has to be asked again. (More than
      // once only if it keeps saying so at once: a read that gets it reset
      // takes its time, and would again.)
      const auto answered = std::chrono::steady_clock::now();
      const auto justSaysSo = [&]() {
        return senseNow().key == CDIO_MMC_SENSE_KEY_UNIT_ATTENTION &&
               std::chrono::steady_clock::now() - answered < std::chrono::seconds(1);
      };
      for (int retries = 3; !ok && retries > 0 && justSaysSo(); retries--) ok = readNow();
      if (!ok) failRead(lba + done);
      done += n;
    }
  }

 private:
  // There's none on macOS, where nothing is read through libcdio.
  Sense senseNow() const { return cdio_ ? lastSense(cdio_.get()) : Sense{}; }

  [[noreturn]] void failRead(int64_t lba) const {
    const Sense sense = senseNow();
    DiscError::Code code = errorCode(sense);
    // A DVD, which isn't read like this. (On a CD, it's a scratch more or
    // less: the last sectors of a track that was recorded by itself.) Or an
    // audio CD that starts with silence; not to be asked of a drive that is
    // in trouble, which may take its time to answer.
    const bool dvd = sense.key == CDIO_MMC_SENSE_KEY_ILLEGAL_REQUEST && isNotACd(cdio_.get());
    if (dvd || (onlyZeros_ && sense.key == 0 && isAudioCd(cdio_.get()))) code = DiscError::Code::WrongKindOfDisc;
    char reason[32] = "";
    if (sense.key != 0) {
      std::snprintf(reason, sizeof(reason), " (sense %X/%02X/%02X)", sense.key, sense.asc, sense.ascq);
    }
    throw DiscError(code, "Read error at sector " + std::to_string(lba) + " of " + source_ + reason + ".");
  }

  // One command for `n` whole sectors: sync, header, subheader, payload and
  // EDC. libcdio's cdio_read_mode2_sectors() isn't an option: it returns
  // them laid out differently on each platform (on Windows without the
  // subheader it documents, on macOS only for Form2 sectors), and on Linux
  // with a command for every single sector.
  bool readDrive(int64_t lba, int64_t n, uint8_t* out) {
    const auto size = static_cast<size_t>(n * kSectorSize);
    std::memset(out, 0, size);
    onlyZeros_ = false;
#ifdef __APPLE__
    dk_cd_read_t request{};
    request.offset = static_cast<uint64_t>(lba) * kCDSectorSizeWhole;
    request.sectorArea =
        kCDSectorAreaSync | kCDSectorAreaHeader | kCDSectorAreaSubHeader | kCDSectorAreaUser | kCDSectorAreaAuxiliary;
    request.sectorType = kCDSectorTypeUnknown;
    request.bufferLength = static_cast<uint32_t>(size);
    request.buffer = out;
    if (::ioctl(fd_, DKIOCCDREAD, &request) == -1) return false;
#else
    constexpr uint8_t kAllHeaders = 3;  // header and subheader
    if (mmc_read_cd(cdio_.get(), out, static_cast<lsn_t>(lba), CDIO_MMC_READ_TYPE_ANY, false, true, kAllHeaders, true,
                    true, 0, 0, kSectorSize, static_cast<uint32_t>(n)) != DRIVER_OP_SUCCESS) {
      return false;
    }
#endif
    // On Windows a command the drive failed still counts as a success, and
    // leaves the buffer as it was: a sector that was really read has its
    // sync pattern and address at least.
    for (int64_t i = 0; i < n; i++) {
      const uint8_t* sector = out + i * kSectorSize;
      onlyZeros_ = std::all_of(sector, sector + kSyncHeaderSize, [](uint8_t b) { return b == 0; });
      if (onlyZeros_) return false;
    }
    return true;
  }

  // Image drivers take no MMC commands, but do return a Mode 2 sector from
  // its subheader on; the sync pattern and address before it are rebuilt.
  bool readImage(int64_t lba, int64_t n, uint8_t* out) {
    constexpr int64_t kMode2Size = M2RAW_SECTOR_SIZE;  // 2336
    static_assert(kSyncHeaderSize + kMode2Size == kSectorSize);
    std::vector<uint8_t> mode2(static_cast<size_t>(n * kMode2Size));
    if (cdio_read_mode2_sectors(cdio_.get(), mode2.data(), static_cast<lsn_t>(lba), true, static_cast<uint32_t>(n)) !=
        DRIVER_OP_SUCCESS) {
      return false;
    }
    for (int64_t i = 0; i < n; i++) {
      uint8_t* sector = out + i * kSectorSize;
      std::memset(sector, 0xff, 12);
      sector[0] = 0;
      sector[11] = 0;
      const int64_t abs = lba + i + kCdLeadinSectors;  // MSF counts the 2 s before LBA 0
      sector[12] = toBcd(abs / kFramesPerSecond / 60);
      sector[13] = toBcd(abs / kFramesPerSecond % 60);
      sector[14] = toBcd(abs % kFramesPerSecond);
      sector[15] = 2;  // Mode 2
      std::memcpy(sector + kSyncHeaderSize, mode2.data() + i * kMode2Size, kMode2Size);
    }
    return true;
  }

  std::string source_;
  std::shared_ptr<const std::atomic<bool>> cancelled_;
  bool isImage_;
  bool onlyZeros_ = false;  // the last command succeeded, by its own account, but a sector of it is empty
  CdioHandle cdio_;
#ifdef __APPLE__
  int fd_ = -1;  // libcdio has no way to read raw sectors here
#endif
};

std::string trimmed(const char* field) {
  std::string s(field);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
  return s;
}

}  // namespace

std::vector<DriveInfo> listDrives() {
  initCdio();
  std::vector<DriveInfo> drives;
  char** devices = cdio_get_devices(DRIVER_DEVICE);
  if (!devices) return drives;
  std::vector<std::string> seen;  // one drive can be listed by several names (/dev/cdrom, /dev/sr0)
  for (char** d = devices; *d; d++) {
    DriveInfo info;
    info.device = *d;
#ifdef _WIN32
    // "\\.\D:", the device's formal name: "D:" does as well, and reads better.
    if (info.device.rfind("\\\\.\\", 0) == 0) info.device.erase(0, 4);
#else
    // Anything mounted as ISO9660 counts as a drive for libcdio, a disc
    // image on a loop device included.
    if (info.device.rfind("/dev/loop", 0) == 0) continue;
#endif
    std::string key = info.device;
    if (key.front() == '/') {
      std::error_code ec;
      const std::filesystem::path real = std::filesystem::canonical(key, ec);
      if (!ec) key = real.string();
    }
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
    seen.push_back(key);

    const CdioHandle p(cdio_open(*d, DRIVER_DEVICE));
    cdio_hwinfo_t hw{};
    if (p && cdio_get_hwinfo(p.get(), &hw)) {
      const std::string model = trimmed(hw.psz_model);
      info.model = trimmed(hw.psz_vendor);
      if (!info.model.empty() && !model.empty()) info.model += ' ';
      info.model += model;
    }
    drives.push_back(std::move(info));
  }
  cdio_free_device_list(devices);
  return drives;
}

LoadedDisc loadDiscFromDrive(const std::string& device, const std::shared_ptr<const std::atomic<bool>>& cancelled) {
  Disc disc;
  DiscImage image;
  {
    const CdioHandle p = openDisc(device, cancelled.get());
    const track_t first = cdio_get_first_track_num(p.get());
    const track_t count = cdio_get_num_tracks(p.get());
    const lsn_t leadout = cdio_get_track_lsn(p.get(), CDIO_CDROM_LEADOUT_TRACK);
    if (isAudioCd(p.get())) {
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
  image.openDevice = [device, cancelled]() -> std::unique_ptr<SectorSource> {
    return std::make_unique<CdioSectorSource>(device, cancelled);
  };
  LoadedDisc loaded = loadDisc(std::move(disc), std::move(image));
  // From here on it's being played, which `cancelled` has no say in.
  loaded.image.openDevice = [device]() -> std::unique_ptr<SectorSource> {
    return std::make_unique<CdioSectorSource>(device, nullptr);
  };
  return loaded;
}

}  // namespace vcd
