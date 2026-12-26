#include "DiscLoader.h"

#include <algorithm>
#include <memory>
#include <regex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

#include "Cdxa.h"
#include "DiscError.h"
#include "DrivePatience.h"
#include "Iso9660.h"
#include "MpegTiming.h"

namespace vcd {

namespace {

// The disc's sectors while it's being opened, from a drive that may still be
// getting ready: the disc was only just put in, or a scratch had the drive
// reset. It's waited for, like DiscStream does for what plays; otherwise
// whatever is read just then would count as damaged.
class PatientSource final : public SectorSource {
 public:
  explicit PatientSource(std::unique_ptr<SectorSource> drive) : drive_(std::move(drive)) {}

  void read(int64_t lba, int64_t count, uint8_t* out) override {
    patience_.begin();
    while (true) {
      try {
        drive_->read(lba, count, out);
        patience_.reset();
        return;
      } catch (const DiscError& e) {
        if (!patience_.has(e.code())) throw;
      }
      std::this_thread::sleep_for(DrivePatience::kPause);
    }
  }

 private:
  std::unique_ptr<SectorSource> drive_;
  DrivePatience patience_;
};

CdxaReader openPatiently(DiscImage image) {
  if (image.openDevice) {
    image.openDevice = [open = image.openDevice]() -> std::unique_ptr<SectorSource> {
      return std::make_unique<PatientSource>(open());
    };
  }
  return CdxaReader::open(image);
}

// Parts of the disc that it can be played without are left out where they're
// damaged. That's not to say if there's no reading it at all.
void rethrowRefusal(const DiscError& e) {
  using Code = DiscError::Code;
  if (e.code() == Code::NoDisc || e.code() == Code::DriveNotReady || e.code() == Code::WrongKindOfDisc) throw e;
}

std::vector<uint8_t> readWholeFile(CdxaReader& reader, const DirEntry& entry, std::optional<uint8_t> fill = {}) {
  // Only used for the small VCD/*.VCD metadata files (LOT.VCD is 64 KB,
  // PSD.VCD at most 256 KB by spec): cap well above that so a corrupt
  // length can't make us read most of the disc into memory.
  constexpr int64_t kMaxMetadataFileBytes = int64_t{4} * 1024 * 1024;
  if (entry.length > kMaxMetadataFileBytes)
    throw DiscError(DiscError::Code::CorruptImage, "VCD metadata file size is corrupt: " + entry.name);
  const int64_t sectorCount = (entry.length + kForm1DataSize - 1) / kForm1DataSize;
  std::vector<uint8_t> data =
      fill ? reader.salvageForm1Range(entry.lba, sectorCount, *fill) : reader.readForm1Range(entry.lba, sectorCount);
  data.resize(static_cast<size_t>(entry.length));
  return data;
}

// LOT.VCD or PSD.VCD: empty if it's missing or can't be read. A scratch on
// part of it costs just the lists in there: 0xFF is "disabled" in the one,
// and the start of nothing in the other.
std::vector<uint8_t> readMenuFile(CdxaReader& reader, const DirRecord& root, const std::string& path) {
  try {
    const std::optional<DirEntry> entry = resolvePath(reader, root, path);
    return entry ? readWholeFile(reader, *entry, uint8_t{0xff}) : std::vector<uint8_t>{};
  } catch (const DiscError& e) {
    rethrowRefusal(e);
    return {};
  }
}

// The disc's chapters, if any.
EntriesFile readEntries(CdxaReader& reader, const DirRecord& root) {
  try {
    const std::optional<DirEntry> entry = resolvePath(reader, root, "VCD/ENTRIES.VCD");
    return entry ? parseEntriesVcd(readWholeFile(reader, *entry)) : EntriesFile{};
  } catch (const DiscError& e) {
    rethrowRefusal(e);
    return {};
  }
}

// The segment items (menu pictures and clips) in SEGMENT/, if any.
std::vector<DirEntry> listSegments(CdxaReader& reader, const DirRecord& root) {
  try {
    const std::optional<DirEntry> dir = resolvePath(reader, root, "SEGMENT");
    return dir ? listDirectory(reader, dir->lba, dir->length) : std::vector<DirEntry>{};
  } catch (const DiscError& e) {
    rethrowRefusal(e);
    return {};
  }
}

// Whether the image holds ISO sector `lba` at all (a .cue can leave out
// some of the disc's tracks, e.g. a multi-file rip with a file missing).
bool inImage(const DiscImage& image, int64_t lba) {
  return std::any_of(image.regions.begin(), image.regions.end(),
                     [lba](const ImageRegion& r) { return lba >= r.isoLba && lba < r.isoLba + r.count; });
}

}  // namespace

LoadedDisc loadDisc(const std::string& cuePath) {
  Disc disc = parseCue(cuePath);
  // Every reader in loadDisc() assumes raw 2352-byte sectors (sync +
  // header + subheader + payload). A MODE2/2336 or MODE1/2048 image would
  // still "load" and then stream garbage, so refuse it up front instead.
  for (const Track& t : disc.tracks) {
    if (t.sectorSize != kSectorSize) {
      throw DiscError(DiscError::Code::UnsupportedFormat,
                      "Track " + std::to_string(t.number) + " uses " + t.mode +
                          ": only raw 2352-byte sector images (MODE2/2352) are supported.");
    }
  }
  DiscImage image = imageLayout(disc);
  return loadDisc(std::move(disc), std::move(image));
}

LoadedDisc loadDisc(Disc disc, DiscImage image) {
  LoadedDisc out;
  out.disc = std::move(disc);
  out.image = std::move(image);

  CdxaReader fsReader = openPatiently(out.image);
  const PvdInfo pvd = readPvd(fsReader);
  out.volumeId = pvd.volumeId;
  out.volumeDescriptor = pvd.sector;

  const std::optional<DirEntry> infoEntry = resolvePath(fsReader, pvd.root, "VCD/INFO.VCD");
  if (!infoEntry)
    throw DiscError(DiscError::Code::NotVideoCd, "VCD/INFO.VCD not found: this doesn't look like a valid Video CD.");
  out.info = parseInfoVcd(readWholeFile(fsReader, *infoEntry));

  // Chapters and menus are worth having, but the videos play without them,
  // one after the other.
  out.entriesFile = readEntries(fsReader, pvd.root);
  if (out.info.pbcEnabled) {
    out.lot = readMenuFile(fsReader, pvd.root, "VCD/LOT.VCD");
    out.psd = readMenuFile(fsReader, pvd.root, "VCD/PSD.VCD");
  }

  // Video tracks: MPEGAV/AVSEQnn.DAT (MUSICnn.DAT on Video CD 1.0 discs)
  // is CD track nn+1. Taken from the filesystem, since a hand-made sheet
  // for a whole-disc .bin often lists nothing but TRACK 01: the ISO
  // filesystem still maps every track onto that one image. A sheet that
  // lists several tracks is followed, though: with a track's FILE left
  // out, the files after it are laid out at that track's ISO LBAs (see
  // imageLayout()), and it would play another track's sectors.
  std::set<int> cueTracks;
  for (const Track& t : out.disc.tracks) cueTracks.insert(t.number);
  const bool followCue = cueTracks.size() > 1;
  const std::optional<DirEntry> mpegavDir = resolvePath(fsReader, pvd.root, "MPEGAV");
  if (mpegavDir && mpegavDir->isDir) {
    static const std::regex kTrackRe(R"(^(?:AVSEQ|MUSIC)(\d{1,2})\.DAT$)", std::regex::icase);
    for (const DirEntry& it : listDirectory(fsReader, mpegavDir->lba, mpegavDir->length)) {
      std::smatch m;
      if (!std::regex_match(it.name, m, kTrackRe)) continue;
      const int trackNumber = std::stoi(m[1]) + 1;
      if (trackNumber < 2 || (followCue && cueTracks.count(trackNumber) == 0)) continue;
      if (it.length == 0 || !inImage(out.image, it.lba)) continue;
      const int64_t sectorCount = (it.length + kForm1DataSize - 1) / kForm1DataSize;
      out.trackStreams[trackNumber] = StreamRef{it.lba, sectorCount};
    }
  }

  // No menus are better than some that lead nowhere: that don't even start,
  // or have videos that can only be got at by chapters that aren't there.
  std::set<int> videos;
  for (const auto& [number, stream] : out.trackStreams) videos.insert(number);
  const int multiplier = out.info.offsetMultiplier;
  if (!psdHasStart(out.lot, out.psd, multiplier) ||
      (out.entriesFile.entries.empty() && !psdWorksWithoutEntries(out.lot, out.psd, multiplier, videos))) {
    out.lot.clear();
    out.psd.clear();
  }

  // Real playback times, from the MPEG timestamps: each track's length, and
  // where each chapter (ENTRIES.VCD entry) starts within its track.
  ScrFinder times(fsReader);
  for (auto& [number, stream] : out.trackStreams) {
    const std::optional<double> start = times.near(stream, stream.lba);
    const std::optional<double> end = times.near(stream, stream.lba + stream.sectorCount - 1, true);
    if (start && end && *end > *start) stream.seconds = *end - *start;
    for (EntriesEntry& e : out.entriesFile.entries) {
      if (e.track != number || !start) continue;
      if (e.isoLba < stream.lba || e.isoLba >= stream.lba + stream.sectorCount) continue;
      const std::optional<double> at = e.isoLba == stream.lba ? start : times.near(stream, e.isoLba);
      if (at && *at >= *start) e.trackSeconds = *at - *start;
    }
  }

  static const std::regex kItemRe(R"(^ITEM(\d{1,9})\.DAT$)", std::regex::icase);
  for (const DirEntry& it : listSegments(fsReader, pvd.root)) {
    std::smatch m;
    if (!std::regex_match(it.name, m, kItemRe)) continue;
    const int64_t sectorCount = (it.length + kForm1DataSize - 1) / kForm1DataSize;
    out.segmentStreams[std::stoi(m[1])] = StreamRef{it.lba, sectorCount};
  }

  fsReader.close();
  return out;
}

DiscPresence lookForDisc(const LoadedDisc& disc) {
  const DiscPresence other = disc.image.openDevice ? DiscPresence::Another : DiscPresence::Gone;
  try {
    CdxaReader reader = CdxaReader::open(disc.image);
    return readPvd(reader).sector == disc.volumeDescriptor ? DiscPresence::Same : other;
  } catch (const DiscError& e) {
    if (e.code() == DiscError::Code::DriveNotReady || e.code() == DiscError::Code::DriveUnreadable) throw;
    return e.code() == DiscError::Code::NoDisc ? DiscPresence::Gone : other;  // not a data disc, say
  }
}

}  // namespace vcd
