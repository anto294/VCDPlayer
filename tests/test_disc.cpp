// .cue parsing, image layout and full disc loading.

#include <cstring>
#include <memory>

#include "Cdxa.h"
#include "Cue.h"
#include "DiscBuilder.h"
#include "DiscLoader.h"
#include "TestSupport.h"

using test::SyntheticVcd;
using vcd::DiscError;

namespace {

int64_t readHeaderIso(const vcd::DiscImage& image, int64_t isoLba) {
  vcd::CdxaReader reader = vcd::CdxaReader::open(image);
  std::vector<uint8_t> raw(vcd::kSectorSize);
  reader.readSectorRaw(isoLba, raw.data());
  return test::headerIsoLba(raw.data());
}

void checkSyntheticDisc(const vcd::LoadedDisc& disc) {
  CHECK_EQ(disc.volumeId, std::string("SYNTHETIC"));
  CHECK(!disc.info.pbcEnabled);
  CHECK_EQ(disc.trackStreams.count(2), size_t{1});
  const vcd::StreamRef video = disc.trackStreams.at(2);
  CHECK_EQ(video.lba, int64_t{SyntheticVcd::kVideoIsoLba});
  CHECK_EQ(video.sectorCount, int64_t{SyntheticVcd::kVideoSectors});
  // The sectors actually read are the right ones (PREGAP accounted for).
  CHECK_EQ(readHeaderIso(disc.image, video.lba), video.lba);
  CHECK_EQ(readHeaderIso(disc.image, video.lba + video.sectorCount - 1), video.lba + video.sectorCount - 1);
  CHECK_EQ(disc.entriesFile.entries.size(), size_t{2});
  CHECK_EQ(disc.entriesFile.entries[1].isoLba, int64_t{SyntheticVcd::kVideoIsoLba + SyntheticVcd::kChapterOffset});
  CHECK_EQ(readHeaderIso(disc.image, disc.entriesFile.entries[1].isoLba), disc.entriesFile.entries[1].isoLba);
  // Playback times from the MPEG pack clocks (see SyntheticVcd).
  CHECK_EQ(video.seconds, (SyntheticVcd::kVideoSectors - 1) * 0.5);
  CHECK_EQ(disc.entriesFile.entries[0].trackSeconds, 0.0);
  CHECK_EQ(disc.entriesFile.entries[1].trackSeconds, SyntheticVcd::kChapterOffset * 0.5);
}

}  // namespace

TEST(loads_from_a_folder_with_a_non_ascii_name) {
  // "Città è perché": paths are UTF-8 throughout vcdcore, and must reach the
  // file APIs as such (on Windows, narrow ones would take the ANSI code page).
  test::TempDir dir;
  const std::string folder = dir.file("Citt\xc3\xa0 \xc3\xa8 perch\xc3\xa9");
  std::filesystem::create_directories(vcd::pathFromUtf8(folder));
  checkSyntheticDisc(vcd::loadDisc(SyntheticVcd().saveSingleIn(folder)));
}

TEST(loads_single_bin_with_pregap) {
  test::TempDir dir;
  checkSyntheticDisc(vcd::loadDisc(SyntheticVcd().saveSingle(dir)));
}

TEST(loads_multi_file_cue) {
  test::TempDir dir;
  const vcd::LoadedDisc disc = vcd::loadDisc(SyntheticVcd().saveMultiFile(dir));
  CHECK_EQ(disc.disc.files.size(), size_t{2});
  checkSyntheticDisc(disc);
}

TEST(loads_whole_disc_bin_with_a_one_track_cue) {
  // A raw whole-disc .bin (the pregap stored in it) with the common
  // hand-made sheet that lists only TRACK 01: the video track is still
  // found, through the filesystem.
  test::TempDir dir;
  SyntheticVcd().wholeDisc().save(dir.file("disc.bin"));
  test::writeText(dir.file("disc.cue"), "FILE \"disc.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  checkSyntheticDisc(vcd::loadDisc(dir.file("disc.cue")));
}

TEST(multi_file_cue_missing_a_track_file_skips_that_track) {
  // The sheet lists TRACK 01 and TRACK 03 but not track 2's file: the
  // second file is laid out where track 2 would be, and must not be
  // played as track 2 (MPEGAV/AVSEQ01.DAT).
  SyntheticVcd vcd;
  test::TempDir dir;
  vcd.image.save(dir.file("track01.bin"), 0, SyntheticVcd::kTrack1Sectors);
  vcd.image.save(dir.file("track03.bin"), SyntheticVcd::kTrack1Sectors, SyntheticVcd::kVideoSectors);
  test::writeText(dir.file("disc.cue"),
                  "FILE \"track01.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n"
                  "FILE \"track03.bin\" BINARY\n  TRACK 03 MODE2/2352\n    PREGAP 00:02:00\n    INDEX 01 00:00:00\n");
  const vcd::LoadedDisc disc = vcd::loadDisc(dir.file("disc.cue"));
  CHECK(disc.trackStreams.empty());
}

TEST(loads_video_cd_1_0_music_tracks) {
  // Video CD 1.0 names its tracks MPEGAV/MUSICnn.DAT instead of AVSEQnn.DAT.
  SyntheticVcd vcd10;
  uint8_t* name = vcd10.image.form1Payload(20) + 33;  // MPEGAV/'s only record
  CHECK(std::memcmp(name, "AVSEQ", 5) == 0);
  std::memcpy(name, "MUSIC", 5);
  test::TempDir dir;
  checkSyntheticDisc(vcd::loadDisc(vcd10.saveSingle(dir)));
}

TEST(pregap_shifts_iso_lbas_after_it) {
  test::TempDir dir;
  const vcd::Disc disc = vcd::parseCue(SyntheticVcd().saveSingle(dir));
  const vcd::DiscImage image = vcd::imageLayout(disc);
  CHECK_EQ(image.regions.size(), size_t{2});
  CHECK_EQ(image.regions[1].fileLba, int64_t{SyntheticVcd::kTrack1Sectors});
  CHECK_EQ(image.regions[1].isoLba, int64_t{SyntheticVcd::kVideoIsoLba});
  // The gap itself is on the disc but not in the file: reading it fails.
  CHECK_DISC_ERROR(readHeaderIso(image, SyntheticVcd::kTrack1Sectors + 10), DiscError::Code::CorruptImage);
}

TEST(cue_with_utf8_bom) {
  test::TempDir dir;
  test::Image(20).save(dir.file("disc.bin"));
  test::writeText(dir.file("disc.cue"),
                  "\xEF\xBB\xBF"
                  "FILE \"disc.bin\" BINARY\r\n TRACK 01 MODE2/2352\r\n INDEX 01 00:00:00\r\n");
  const vcd::Disc disc = vcd::parseCue(dir.file("disc.cue"));
  CHECK_EQ(disc.tracks.size(), size_t{1});
}

TEST(cue_bin_name_case_and_windows_path) {
  // The .bin found must be the file on disk, however the .cue spells it.
  // Compared as files, not strings: on a case-insensitive filesystem
  // (Windows) "DISC.BIN" is already the right name as written.
  auto sameFile = [](const std::string& a, const std::string& b) {
    return std::filesystem::equivalent(vcd::pathFromUtf8(a), vcd::pathFromUtf8(b));
  };
  test::TempDir dir;
  test::Image(20).save(dir.file("disc.bin"));
  test::writeText(dir.file("a.cue"), "FILE \"DISC.BIN\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK(sameFile(vcd::parseCue(dir.file("a.cue")).files[0], dir.file("disc.bin")));
  test::writeText(dir.file("b.cue"), "FILE \"C:\\rips\\Disc.Bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK(sameFile(vcd::parseCue(dir.file("b.cue")).files[0], dir.file("disc.bin")));
}

TEST(cue_with_unquoted_file_name) {
  auto sameFile = [](const std::string& a, const std::string& b) {
    return std::filesystem::equivalent(vcd::pathFromUtf8(a), vcd::pathFromUtf8(b));
  };
  test::TempDir dir;
  test::Image(20).save(dir.file("disc.bin"));
  test::writeText(dir.file("disc.cue"), "FILE disc.bin BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  const vcd::Disc disc = vcd::parseCue(dir.file("disc.cue"));
  CHECK_EQ(disc.tracks.size(), size_t{1});
  CHECK(sameFile(disc.files[0], dir.file("disc.bin")));
}

TEST(cue_errors) {
  test::TempDir dir;
  CHECK_DISC_ERROR(vcd::parseCue(dir.file("missing.cue")), DiscError::Code::CueUnreadable);
  test::writeText(dir.file("noindex.cue"), "FILE \"x.bin\" BINARY\n TRACK 01 MODE2/2352\n");
  CHECK_DISC_ERROR(vcd::parseCue(dir.file("noindex.cue")), DiscError::Code::CueInvalid);
  test::writeText(dir.file("nobin.cue"), "FILE \"x.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::loadDisc(dir.file("nobin.cue")), DiscError::Code::BinUnreadable);
}

TEST(rejects_non_raw_sector_images) {
  test::TempDir dir;
  test::Image(20).save(dir.file("disc.bin"));
  test::writeText(dir.file("disc.cue"), "FILE \"disc.bin\" BINARY\n TRACK 01 MODE2/2336\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::loadDisc(dir.file("disc.cue")), DiscError::Code::UnsupportedFormat);
}

TEST(not_a_video_cd) {
  test::TempDir dir;
  test::Image(40).save(dir.file("disc.bin"));  // no PVD at all
  test::writeText(dir.file("disc.cue"), "FILE \"disc.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::loadDisc(dir.file("disc.cue")), DiscError::Code::NotVideoCd);
}

namespace {

// A disc held in memory, read through DiscImage::openDevice as a drive's
// would be. Counts its readers: each CdxaReader must open its own.
struct MemoryDisc {
  test::Image image = SyntheticVcd().wholeDisc();
  int opened = 0;

  class Source final : public vcd::SectorSource {
   public:
    explicit Source(const test::Image& image) : image_(image) {}
    void read(int64_t lba, int64_t count, uint8_t* out) override {
      if (lba < 0 || lba + count > image_.sectors()) throw DiscError(DiscError::Code::DriveUnreadable, "out of range");
      std::memcpy(out, image_.sector(static_cast<int>(lba)), static_cast<size_t>(count) * vcd::kSectorSize);
    }

   private:
    const test::Image& image_;
  };

  vcd::DiscImage discImage() {
    vcd::DiscImage d;
    d.regions.push_back(vcd::ImageRegion{0, 0, 0, image.sectors()});
    d.openDevice = [this]() -> std::unique_ptr<vcd::SectorSource> {
      opened++;
      return std::make_unique<Source>(image);
    };
    return d;
  }

  static vcd::Disc trackList() {
    vcd::Disc disc;
    for (int n : {1, 2}) {
      vcd::Track t;
      t.number = n;
      t.mode = "MODE2/2352";
      disc.tracks.push_back(t);
    }
    return disc;
  }
};

}  // namespace

TEST(loads_a_disc_through_a_sector_source) {
  MemoryDisc memory;
  const vcd::LoadedDisc disc = vcd::loadDisc(MemoryDisc::trackList(), memory.discImage());
  checkSyntheticDisc(disc);
  CHECK(memory.opened > 0);

  // The loaded disc keeps reading from the device, through a reader of
  // its own: the video track's payload, as mpv would get it.
  const int before = memory.opened;
  vcd::CdxaReader reader = vcd::CdxaReader::open(disc.image);
  CHECK_EQ(memory.opened, before + 1);
  const vcd::StreamRef video = disc.trackStreams.at(2);
  const std::vector<uint8_t> payload = reader.readForm2Range(video.lba, video.sectorCount);
  CHECK_EQ(payload.size(), static_cast<size_t>(video.sectorCount) * vcd::kForm2DataSize);
  CHECK(std::memcmp(payload.data(), memory.image.sector(static_cast<int>(video.lba)) + vcd::kForm1DataOffset,
                    vcd::kForm2DataSize) == 0);
  CHECK_EQ(readHeaderIso(disc.image, SyntheticVcd::kVideoIsoLba + 3), int64_t{SyntheticVcd::kVideoIsoLba + 3});

  // Nothing is read past what the drive reported as the disc's end.
  CHECK_DISC_ERROR(reader.readForm2Range(memory.image.sectors() - 1, 2), DiscError::Code::CorruptImage);
}

TEST(sector_source_read_errors_reach_the_caller) {
  MemoryDisc memory;
  vcd::DiscImage image = memory.discImage();
  image.regions[0].count += 5;  // the drive claims sectors it then can't read
  vcd::CdxaReader reader = vcd::CdxaReader::open(image);
  CHECK_DISC_ERROR(reader.readForm2Range(memory.image.sectors(), 1), DiscError::Code::DriveUnreadable);
}
