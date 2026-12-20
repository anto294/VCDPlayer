// Reading a disc through libcdio (vcddrive). There's no drive in CI, so
// these go through libcdio's BIN/CUE driver, which serves an image the way
// its drive drivers serve a disc: same calls, same Mode 2 sector reads.

#include <cstring>
#include <vector>

#include "CdDrive.h"
#include "Cdxa.h"
#include "DiscBuilder.h"
#include "TestSupport.h"

using test::SyntheticVcd;
using vcd::DiscError;

namespace {

// The synthetic disc as one whole-disc .bin, with a sheet listing both
// tracks the way a drive's table of contents does.
std::string saveWholeDisc(const test::TempDir& dir, const test::Image& whole) {
  whole.save(dir.file("disc.bin"));
  test::writeText(dir.file("disc.cue"),
                  "FILE \"disc.bin\" BINARY\n"
                  "  TRACK 01 MODE2/2352\n"
                  "    INDEX 01 00:00:00\n"
                  "  TRACK 02 MODE2/2352\n"
                  "    INDEX 00 00:04:00\n"    // ISO 300: the pregap
                  "    INDEX 01 00:06:00\n");  // ISO 450: the video
  return dir.file("disc.cue");
}

}  // namespace

TEST(drive_loads_a_video_cd) {
  test::TempDir dir;
  const test::Image whole = SyntheticVcd().wholeDisc();
  const vcd::LoadedDisc disc = vcd::loadDiscFromDrive(saveWholeDisc(dir, whole));

  CHECK_EQ(disc.volumeId, std::string("SYNTHETIC"));
  CHECK_EQ(disc.disc.tracks.size(), size_t{2});
  CHECK_EQ(disc.trackStreams.count(2), size_t{1});
  const vcd::StreamRef video = disc.trackStreams.at(2);
  CHECK_EQ(video.lba, int64_t{SyntheticVcd::kVideoIsoLba});
  CHECK_EQ(video.sectorCount, int64_t{SyntheticVcd::kVideoSectors});
  CHECK_EQ(video.seconds, (SyntheticVcd::kVideoSectors - 1) * 0.5);
  CHECK_EQ(disc.entriesFile.entries.size(), size_t{2});

  // Sectors come back whole: the header libcdio leaves out is rebuilt,
  // the subheader and payload are the disc's own.
  vcd::CdxaReader reader = vcd::CdxaReader::open(disc.image);
  std::vector<uint8_t> raw(vcd::kSectorSize);
  for (const int lba :
       {0, 16, SyntheticVcd::kVideoIsoLba, SyntheticVcd::kVideoIsoLba + SyntheticVcd::kVideoSectors - 1}) {
    reader.readSectorRaw(lba, raw.data());
    CHECK_EQ(test::headerIsoLba(raw.data()), int64_t{lba});
    CHECK(raw[0] == 0 && raw[1] == 0xff && raw[10] == 0xff && raw[11] == 0 && raw[15] == 2);
    CHECK(std::memcmp(raw.data() + 16, whole.sector(lba) + 16, vcd::kSectorSize - 16) == 0);
  }
  const std::vector<uint8_t> payload = reader.readForm2Range(video.lba, video.sectorCount);
  for (int i = 0; i < SyntheticVcd::kVideoSectors; i++) {
    CHECK(std::memcmp(payload.data() + static_cast<size_t>(i) * vcd::kForm2DataSize,
                      whole.sector(SyntheticVcd::kVideoIsoLba + i) + vcd::kForm1DataOffset, vcd::kForm2DataSize) == 0);
  }
}

TEST(drive_errors) {
  test::TempDir dir;
  CHECK_DISC_ERROR(vcd::loadDiscFromDrive(dir.file("missing.cue")), DiscError::Code::DriveUnreadable);

  test::Image(40).save(dir.file("audio.bin"));
  test::writeText(dir.file("audio.cue"), "FILE \"audio.bin\" BINARY\n TRACK 01 AUDIO\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::loadDiscFromDrive(dir.file("audio.cue")), DiscError::Code::NotVideoCd);

  test::Image(40).save(dir.file("data.bin"));  // a data CD with no filesystem
  test::writeText(dir.file("data.cue"), "FILE \"data.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::loadDiscFromDrive(dir.file("data.cue")), DiscError::Code::NotVideoCd);
}

TEST(listing_drives_does_not_fail_without_any) { (void)vcd::listDrives(); }
