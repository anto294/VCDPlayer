// .cue parsing, image layout and full disc loading.

#include <cstring>
#include <future>

#include "Cdxa.h"
#include "Cue.h"
#include "DiscBuilder.h"
#include "DiscLoader.h"
#include "FakeDrive.h"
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

TEST(postgap_shifts_iso_lbas_after_it) {
  // The same disc, its two seconds put down as track 1's POSTGAP, or half as
  // that and half as track 2's PREGAP.
  for (const char* gaps : {"    POSTGAP 00:02:00\n  TRACK 02 MODE2/2352\n",
                           "    POSTGAP 00:01:00\n  TRACK 02 MODE2/2352\n    PREGAP 00:01:00\n"}) {
    test::TempDir dir;
    SyntheticVcd().saveSingle(dir);
    test::writeText(dir.file("disc.cue"), std::string("FILE \"disc.bin\" BINARY\n  TRACK 01 MODE2/2352\n") +
                                              "    INDEX 01 00:00:00\n" + gaps + "    INDEX 01 00:04:00\n");
    checkSyntheticDisc(vcd::loadDisc(dir.file("disc.cue")));
  }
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

TEST(cue_in_a_windows_code_page) {
  // "Città – 1.bin" in Windows-1252: 0xE0 and 0x96.
  test::TempDir dir;
  test::Image(20).save(dir.file("Citt\xC3\xA0 \xE2\x80\x93 1.bin"));
  test::writeText(dir.file("d.cue"), "FILE \"Citt\xE0 \x96 1.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_EQ(vcd::parseCue(dir.file("d.cue")).files.at(0), dir.file("Citt\xC3\xA0 \xE2\x80\x93 1.bin"));
  // The same name in UTF-8 is left as it is.
  test::writeText(dir.file("u.cue"),
                  "FILE \"Citt\xC3\xA0 \xE2\x80\x93 1.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_EQ(vcd::parseCue(dir.file("u.cue")).files.at(0), dir.file("Citt\xC3\xA0 \xE2\x80\x93 1.bin"));
}

TEST(cue_whose_image_was_renamed) {
  // Or named in a code page there's no knowing: GBK here.
  const auto sheet = [](const std::string& file) {
    return "FILE \"" + file + "\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n";
  };
  test::TempDir dir;
  test::Image(20).save(dir.file("\xE5\xBD\xB1\xE7\xA2\x9F.bin"));
  test::writeText(dir.file("disc.cue"), sheet("\xD3\xB0\xB5\xFA.bin"));
  const auto finds = [&](const std::string& name) {
    return std::filesystem::equivalent(vcd::pathFromUtf8(vcd::parseCue(dir.file("disc.cue")).files.front()),
                                       vcd::pathFromUtf8(dir.file(name)));
  };
  CHECK(finds("\xE5\xBD\xB1\xE7\xA2\x9F.bin"));
  // Whatever the sheet itself is called.
  test::writeText(dir.file("sheet.txt"), sheet("whatever.bin"));
  std::filesystem::remove(vcd::pathFromUtf8(dir.file("disc.cue")));
  CHECK_EQ(vcd::imageLayout(vcd::parseCue(dir.file("sheet.txt"))).regions.size(), size_t{1});
  // It may be the image of the other sheet that's there.
  test::writeText(dir.file("disc.cue"), sheet("whatever.bin"));
  CHECK_DISC_ERROR(vcd::imageLayout(vcd::parseCue(dir.file("sheet.txt"))), DiscError::Code::BinUnreadable);
  test::writeText(dir.file("other disc.cue"), sheet("whatever.bin"));
  CHECK_DISC_ERROR(vcd::imageLayout(vcd::parseCue(dir.file("disc.cue"))), DiscError::Code::BinUnreadable);
  std::filesystem::remove(vcd::pathFromUtf8(dir.file("other disc.cue")));
  // Two of them: neither, unless one is called like the sheet.
  test::Image(20).save(dir.file("other.bin"));
  CHECK_DISC_ERROR(vcd::imageLayout(vcd::parseCue(dir.file("disc.cue"))), DiscError::Code::BinUnreadable);
  test::Image(20).save(dir.file("Disc.BIN"));
  CHECK(finds("Disc.BIN"));
  // Only a sheet for one image can do without its name.
  test::writeText(dir.file("disc.cue"),
                  sheet("a.bin") + "FILE \"b.bin\" BINARY\n TRACK 02 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_DISC_ERROR(vcd::imageLayout(vcd::parseCue(dir.file("disc.cue"))), DiscError::Code::BinUnreadable);
}

TEST(cue_with_its_image_in_a_folder) {
  test::TempDir dir;
  std::filesystem::create_directory(vcd::pathFromUtf8(dir.file("images")));
  test::Image(20).save(dir.file("images/Disc.bin"));
  for (const char* name : {"images/Disc.bin", "images\\Disc.bin", "images\\DISC.BIN"}) {
    test::writeText(dir.file("disc.cue"),
                    std::string("FILE \"") + name + "\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
    CHECK_EQ(vcd::imageLayout(vcd::parseCue(dir.file("disc.cue"))).regions.size(), size_t{1});
  }
}

#ifdef __linux__
TEST(cue_and_image_named_in_the_same_code_page) {
  // Unpacked without converting names: the file's name is the sheet's very
  // bytes, which aren't UTF-8 (nor need they be Windows-1252).
  test::TempDir dir;
  const std::string bin = dir.file("") + "Citt\xE0.bin";
  test::Image(20).save(bin);
  test::writeText(dir.file("d.cue"), "FILE \"Citt\xE0.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 00:00:00\n");
  CHECK_EQ(vcd::parseCue(dir.file("d.cue")).files.at(0), bin);
}
#endif

TEST(what_is_not_a_cue_sheet) {
  test::TempDir dir;
  test::Image(600).save(dir.file("disc.bin"));  // 1.4 MB: the image opened instead of its sheet
  CHECK_DISC_ERROR(vcd::parseCue(dir.file("disc.bin")), DiscError::Code::CueInvalid);
  test::writeText(dir.file("long.cue"), "FILE " + std::string(1000000, 'x') + " BINARY\n");
  CHECK_DISC_ERROR(vcd::parseCue(dir.file("long.cue")), DiscError::Code::CueInvalid);
  for (const char* sheet : {"FILE \"x.bin\" BINARY\n TRACK 99999999999999999999 MODE2/2352\n INDEX 01 00:00:00\n",
                            "FILE \"x.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 99999999999999999999 00:00:00\n",
                            "FILE \"x.bin\" BINARY\n TRACK 01 MODE2/2352\n INDEX 01 99999999999999999999:00:00\n"}) {
    test::writeText(dir.file("big.cue"), sheet);
    CHECK_DISC_ERROR(vcd::parseCue(dir.file("big.cue")), DiscError::Code::CueInvalid);
  }
}

TEST(zero_padded_names) {
  SyntheticVcd source;
  std::memcpy(source.image.form1Payload(16) + 40, "ZEROS\0\0\0\0\0", 10);
  std::memset(source.image.form1Payload(21) + 0x0a, 0, 16);  // no album name
  test::TempDir dir;
  const vcd::LoadedDisc disc = vcd::loadDisc(source.saveSingle(dir));
  CHECK_EQ(disc.volumeId, std::string("ZEROS"));
  CHECK_EQ(disc.info.album, std::string());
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

TEST(loads_a_disc_through_a_sector_source) {
  test::FakeDrive drive(SyntheticVcd().wholeDisc());
  vcd::Disc tracks;
  for (int n : {1, 2}) {
    vcd::Track t;
    t.number = n;
    t.mode = "MODE2/2352";
    tracks.tracks.push_back(t);
  }
  const vcd::LoadedDisc disc = vcd::loadDisc(tracks, drive.image());
  checkSyntheticDisc(disc);
  CHECK(drive.opened > 0);

  // The loaded disc keeps reading from the drive, through a reader of its
  // own: the video track's payload, as mpv would get it.
  const int before = drive.opened;
  vcd::CdxaReader reader = vcd::CdxaReader::open(disc.image);
  CHECK_EQ(drive.opened, before + 1);
  const vcd::StreamRef video = disc.trackStreams.at(2);
  const std::vector<uint8_t> payload = reader.readForm2Range(video.lba, video.sectorCount);
  CHECK_EQ(payload.size(), static_cast<size_t>(video.sectorCount) * vcd::kForm2DataSize);
  CHECK(std::memcmp(payload.data(), drive.disc.form1Payload(static_cast<int>(video.lba)), vcd::kForm2DataSize) == 0);
  CHECK_EQ(readHeaderIso(disc.image, SyntheticVcd::kVideoIsoLba + 3), int64_t{SyntheticVcd::kVideoIsoLba + 3});

  // Nothing is read past what the drive reported as the disc's end.
  CHECK_DISC_ERROR(reader.readForm2Range(drive.disc.sectors() - 1, 2), DiscError::Code::CorruptImage);
}

TEST(disc_opens_once_the_drive_is_ready) {
  // All at once, since the pauses are real.
  std::vector<std::future<void>> all;
  for (const int when : {1, 3, 5, 7, 9}) {
    // It refuses a read in the middle of it all, twice: nothing is missing.
    all.push_back(std::async(std::launch::async, [when]() {
      test::FakeDrive drive(SyntheticVcd().wholeDisc());
      drive.onRead = [&]() {
        if (drive.reads == when) drive.notReady = 2;
      };
      const vcd::LoadedDisc disc = vcd::loadDisc(vcd::Disc{}, drive.image());
      CHECK_EQ(drive.failedReads, 2);
      checkSyntheticDisc(disc);
    }));
    // Taken out meanwhile, it isn't a disc with a few things missing.
    all.push_back(std::async(std::launch::async, [when]() {
      test::FakeDrive drive(SyntheticVcd().wholeDisc());
      drive.onRead = [&]() { drive.ejected = drive.reads >= when; };
      CHECK_DISC_ERROR(vcd::loadDisc(vcd::Disc{}, drive.image()), DiscError::Code::NoDisc);
    }));
  }
  for (std::future<void>& one : all) one.get();
}

TEST(what_can_be_read_of_a_scratched_file_counts) {
  test::Image image(40);
  for (int s = 0; s < 40; s++) std::memset(image.form1Payload(s), s, vcd::kForm1DataSize);
  test::FakeDrive drive(std::move(image));
  vcd::CdxaReader reader = vcd::CdxaReader::open(drive.image());
  drive.unreadable = {12, 13};
  const std::vector<uint8_t> data = reader.salvageForm1Range(10, 5, 0xff);
  for (int s = 0; s < 5; s++) CHECK_EQ(int{data[s * vcd::kForm1DataSize]}, s == 2 || s == 3 ? 0xff : 10 + s);
  CHECK_DISC_ERROR(reader.salvageForm1Range(12, 2, 0), DiscError::Code::DriveUnreadable);  // nothing at all
  CHECK_DISC_ERROR(reader.salvageForm1Range(12, 1, 0), DiscError::Code::DriveUnreadable);
  // Seconds for each that can't be read: that mustn't go on for minutes...
  for (int s = 12; s < 40; s++) drive.unreadable.insert(s);
  drive.failedReads = 0;
  const std::vector<uint8_t> little = reader.salvageForm1Range(8, 32, 0xff);
  for (int s = 0; s < 32; s++) CHECK_EQ(int{little[s * vcd::kForm1DataSize]}, s < 4 ? 8 + s : 0xff);
  CHECK(drive.failedReads <= 9);
  drive.failedReads = 0;
  CHECK_DISC_ERROR(reader.salvageForm1Range(12, 28, 0), DiscError::Code::DriveUnreadable);
  CHECK(drive.failedReads <= 9);
  // ...nor cost what comes after a few of them.
  drive.unreadable = {2, 5, 8, 11, 14, 15};
  const std::vector<uint8_t> most = reader.salvageForm1Range(0, 40, 0xff);
  for (int s = 0; s < 40; s++) {
    const bool lost = drive.unreadable.count(s) != 0 || s == 12 || (s >= 14 && s < 18);
    CHECK_EQ(int{most[s * vcd::kForm1DataSize]}, lost ? 0xff : s);
  }
  drive.ejected = true;  // not a scratch
  CHECK_DISC_ERROR(reader.salvageForm1Range(10, 5, 0), DiscError::Code::NoDisc);

  // A directory of two sectors, with a scratch on the first. (The root's
  // records are written again to have MPEGAV that long.)
  SyntheticVcd source;
  uint8_t* root = source.image.form1Payload(18);
  std::memset(root, 0, vcd::kForm1DataSize);
  const size_t off = SyntheticVcd::dirRecord(root, "VCD", 19, 2048, true);
  SyntheticVcd::dirRecord(root + off, "MPEGAV", 30, 4096, true);
  SyntheticVcd::dirRecord(source.image.form1Payload(30), "AVSEQ01.DAT;1", SyntheticVcd::kVideoIsoLba, 2048, false);
  SyntheticVcd::dirRecord(source.image.form1Payload(31), "AVSEQ02.DAT;1", SyntheticVcd::kVideoIsoLba + 1, 2048, false);
  test::FakeDrive disc(source.wholeDisc());
  CHECK_EQ(vcd::loadDisc(vcd::Disc{}, disc.image()).trackStreams.size(), size_t{2});
  disc.unreadable = {30};
  const vcd::LoadedDisc loaded = vcd::loadDisc(vcd::Disc{}, disc.image());
  CHECK_EQ(loaded.trackStreams.size(), size_t{1});
  CHECK_EQ(loaded.trackStreams.count(3), size_t{1});
}

TEST(tracks_with_nothing_in_them_are_left_out) {
  SyntheticVcd source;
  uint8_t* mpegav = source.image.form1Payload(20);
  const size_t off = SyntheticVcd::dirRecord(mpegav, "AVSEQ01.DAT;1", SyntheticVcd::kVideoIsoLba,
                                             SyntheticVcd::kVideoSectors * 2048, false);
  SyntheticVcd::dirRecord(mpegav + off, "AVSEQ02.DAT;1", SyntheticVcd::kVideoIsoLba, 0, false);
  test::FakeDrive drive(source.wholeDisc());
  const vcd::LoadedDisc disc = vcd::loadDisc(vcd::Disc{}, drive.image());
  CHECK_EQ(disc.trackStreams.size(), size_t{1});
  CHECK_EQ(disc.trackStreams.count(2), size_t{1});
}

TEST(sector_source_read_errors_reach_the_caller) {
  test::FakeDrive drive(SyntheticVcd().wholeDisc());
  drive.unreadable = {50};
  vcd::CdxaReader reader = vcd::CdxaReader::open(drive.image());
  CHECK_EQ(reader.readForm2Range(40, 10).size(), size_t{10} * vcd::kForm2DataSize);
  CHECK_DISC_ERROR(reader.readForm2Range(40, 11), DiscError::Code::DriveUnreadable);
  CHECK_DISC_ERROR(reader.readForm1Range(50, 1), DiscError::Code::DriveUnreadable);
}

TEST(disc_opens_without_its_chapters_and_menus) {
  // ENTRIES.VCD is ISO sector 22; LOT.VCD and PSD.VCD are given 23 and 24.
  SyntheticVcd source;
  test::putBe32(source.image.form1Payload(21) + 0x2c, 64);  // INFO.VCD: there are menus
  uint8_t* dir = source.image.form1Payload(19);
  size_t off = SyntheticVcd::dirRecord(dir, "INFO.VCD;1", 21, 2048, false);
  off += SyntheticVcd::dirRecord(dir + off, "ENTRIES.VCD;1", 22, 2048, false);
  off += SyntheticVcd::dirRecord(dir + off, "LOT.VCD;1", 23, 2048, false);
  SyntheticVcd::dirRecord(dir + off, "PSD.VCD;1", 24, 64, false);
  vcd::Disc tracks;
  for (const int n : {1, 2}) {
    vcd::Track t;
    t.number = n;
    tracks.tracks.push_back(t);
  }

  test::FakeDrive drive(source.wholeDisc());
  uint8_t* lot = drive.disc.form1Payload(23);
  uint8_t* psd = drive.disc.form1Payload(24);
  std::memset(lot, 0xff, 2048);
  test::putBe16(lot + 2, 0);  // LOT.VCD: list 1 is at 0
  auto list = [&](int at, int item, int next) {
    psd[at] = 0x10;  // a play list, of one item
    psd[at + 1] = 1;
    for (const int field : {4, 6, 8}) test::putBe16(psd + at + field, 0xffff);
    if (next >= 0) test::putBe16(psd + at + 6, static_cast<uint16_t>(next / 8));
    test::putBe16(psd + at + 14, static_cast<uint16_t>(item));
  };
  list(0, 2, 16);
  list(16, 1000, 32);
  list(32, 3, 0);  // and back
  vcd::LoadedDisc disc = vcd::loadDisc(tracks, drive.image());
  CHECK_EQ(disc.entriesFile.entries.size(), size_t{2});
  CHECK_EQ(disc.lot.size(), size_t{2048});
  CHECK_EQ(disc.psd.size(), size_t{64});

  drive.unreadable = {22, 24};  // scratched
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(disc.entriesFile.entries.empty());
  CHECK(disc.psd.empty());
  CHECK_EQ(disc.trackStreams.count(2), size_t{1});

  // Only the chapters: that's no matter to the menus, even if they name one,
  // here in the third list of a chain that starts at the first.
  drive.unreadable = {22};
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(!disc.lot.empty() && !disc.psd.empty());
  list(32, 100, 0);  // an entry point
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(!disc.lot.empty() && !disc.psd.empty());
  // But they're of no use if that's the only way to a video, even if there's
  // a list with it that nothing leads to.
  list(0, 1000, 16);
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(disc.lot.empty() && disc.psd.empty());
  test::putBe16(lot + 4, 6);  // list 2
  list(48, 2, 0);
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(disc.lot.empty() && disc.psd.empty());
  test::putBe16(lot + 4, 0xffff);
  // The same if the file can be read, but there's nothing in it.
  drive.unreadable.clear();
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(!disc.lot.empty());
  uint8_t* entries = drive.disc.form1Payload(22);
  const uint8_t count = entries[0x0b];
  entries[0x0b] = 0;
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK(disc.lot.empty() && disc.psd.empty());
  entries[0x0b] = count;

  // Menus that can be read, but don't start.
  const uint8_t type = psd[0];
  for (const int nonsense : {0x00, 0x1f, 0xff}) {  // an end list is one, as a start
    psd[0] = static_cast<uint8_t>(nonsense);
    disc = vcd::loadDisc(tracks, drive.image());
    CHECK(disc.lot.empty() && disc.psd.empty());
    CHECK_EQ(disc.trackStreams.count(2), size_t{1});
  }
  psd[0] = type;
  test::putBe16(lot + 2, 0xffff);
  CHECK(vcd::loadDisc(tracks, drive.image()).lot.empty());
  test::putBe16(lot + 2, 0);

  drive.unreadable = {24};  // only the menus
  disc = vcd::loadDisc(tracks, drive.image());
  CHECK_EQ(disc.entriesFile.entries.size(), size_t{2});

  drive.unreadable = {21};  // INFO.VCD: this one says it's a Video CD at all
  CHECK_DISC_ERROR(vcd::loadDisc(tracks, drive.image()), DiscError::Code::DriveUnreadable);
}

TEST(looks_for_the_disc) {
  using vcd::DiscPresence;
  test::FakeDrive drive(SyntheticVcd().wholeDisc());
  const vcd::LoadedDisc disc = vcd::loadDisc(vcd::Disc{}, drive.image());
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Same);
  drive.unreadable = {SyntheticVcd::kVideoIsoLba, SyntheticVcd::kVideoIsoLba + 1};  // scratched, but there
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Same);
  // No telling, for now.
  drive.notReady = 1;
  CHECK_DISC_ERROR(vcd::lookForDisc(disc), DiscError::Code::DriveNotReady);
  drive.unreadable.insert(16);
  CHECK_DISC_ERROR(vcd::lookForDisc(disc), DiscError::Code::DriveUnreadable);
  drive.unreadable.clear();
  drive.disc.form1Payload(16)[813] ^= 1;  // another one of the same name, made at another time
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Another);
  std::memset(drive.disc.form1Payload(16), 0, 2048);  // an audio CD
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Another);
  drive.wrongKind = true;  // a Blu-ray in a DVD drive
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Another);
  drive.wrongKind = false;
  drive.ejected = true;
  CHECK(vcd::lookForDisc(disc) == DiscPresence::Gone);

  test::TempDir dir;
  const vcd::LoadedDisc image = vcd::loadDisc(SyntheticVcd().saveSingle(dir));
  CHECK(vcd::lookForDisc(image) == DiscPresence::Same);
  test::Image(300).save(dir.file("disc.bin"));  // nothing that was open any more
  CHECK(vcd::lookForDisc(image) == DiscPresence::Gone);
  std::filesystem::remove(vcd::pathFromUtf8(dir.file("disc.bin")));
  CHECK(vcd::lookForDisc(image) == DiscPresence::Gone);
}
