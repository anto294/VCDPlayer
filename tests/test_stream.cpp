// DiscStream, what mpv reads a track or segment item from: over an image
// file and over a drive, damaged discs included.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "DiscStream.h"
#include "DrivePatience.h"
#include "FakeDrive.h"
#include "MpegTiming.h"
#include "PbcEngine.h"
#include "TestSupport.h"

namespace {

constexpr int kPayload = vcd::kForm2DataSize;
constexpr int kFirst = 30;  // where the stream starts on the disc

// Every payload byte tells which sector and offset it belongs to.
char expectedByte(int64_t streamOffset) {
  const int64_t sector = kFirst + streamOffset / kPayload;
  return static_cast<char>((sector * 31 + streamOffset % kPayload) % 251 + 1);  // never 0
}

test::Image patternDisc(int sectors) {
  test::Image image(sectors);
  for (int s = 0; s < sectors; s++) {
    image.stamp(s, s);
    for (int i = 0; i < kPayload; i++) {
      image.form1Payload(s)[i] = static_cast<uint8_t>((int64_t{s} * 31 + i) % 251 + 1);
    }
  }
  return image;
}

std::string readAll(vcd::DiscStream& stream, uint64_t request, int64_t* error = nullptr) {
  std::string all;
  std::vector<char> buf(request);
  while (true) {
    const int64_t n = stream.read(buf.data(), request);
    if (error) *error = n;
    if (n <= 0) return all;
    CHECK(n <= static_cast<int64_t>(request));
    all.append(buf.data(), static_cast<size_t>(n));
  }
}

bool sectorIsGood(const std::string& data, int64_t sector) {
  for (int64_t at = sector * kPayload; at < (sector + 1) * kPayload; at++) {
    if (data[static_cast<size_t>(at)] != expectedByte(at)) return false;
  }
  return true;
}

bool sectorIsZero(const std::string& data, int64_t sector) {
  const auto begin = data.begin() + sector * kPayload;
  return std::all_of(begin, begin + kPayload, [](char c) { return c == 0; });
}

}  // namespace

TEST(stream_is_the_payloads_end_to_end) {
  test::TempDir dir;
  patternDisc(kFirst + 60).save(dir.file("d.bin"));
  vcd::DiscImage image;
  image.files = {dir.file("d.bin")};
  image.regions.push_back(vcd::ImageRegion{0, 0, 0, kFirst + 60});
  test::FakeDrive drive(patternDisc(kFirst + 60));

  for (const vcd::DiscImage& source : {image, drive.image()}) {
    for (const uint64_t request : {uint64_t{777}, uint64_t{2324}, uint64_t{65536}, uint64_t{1000000}}) {
      vcd::DiscStream stream(source, kFirst, 60);
      CHECK_EQ(stream.size(), int64_t{60} * kPayload);
      int64_t last = -1;
      const std::string data = readAll(stream, request, &last);
      CHECK_EQ(last, int64_t{0});  // the end, not an error
      CHECK_EQ(data.size(), static_cast<size_t>(60 * kPayload));
      for (int s = 0; s < 60; s++) CHECK(sectorIsGood(data, s));
    }
  }
}

TEST(stream_seeks) {
  test::FakeDrive drive(patternDisc(kFirst + 60));
  vcd::DiscStream stream(drive.image(), kFirst, 60);
  char c = 0;
  for (const int64_t at : {int64_t{100000}, int64_t{5}, int64_t{60} * kPayload - 1, int64_t{0}}) {
    CHECK(stream.seek(at));
    CHECK_EQ(stream.read(&c, 1), int64_t{1});
    CHECK_EQ(c, expectedByte(at));
  }
  CHECK(stream.seek(stream.size()));
  CHECK_EQ(stream.read(&c, 1), int64_t{0});
  CHECK(!stream.seek(stream.size() + 1));
  CHECK(!stream.seek(-1));
}

TEST(stream_reads_a_drive_in_single_commands_and_never_twice) {
  test::FakeDrive drive(patternDisc(kFirst + 200));
  vcd::DiscStream stream(drive.image(), kFirst, 200);
  CHECK(stream.seek(1000));  // as after a seek of mpv's: not at a sector's start
  readAll(stream, 131072);
  CHECK_EQ(drive.sectorsRead, int64_t{200});
  CHECK(drive.largestRead <= 16);
}

TEST(stream_turns_unreadable_sectors_into_zeros) {
  test::FakeDrive drive(patternDisc(kFirst + 100));
  drive.unreadable = {kFirst + 0, kFirst + 40, kFirst + 99};
  vcd::DiscStream stream(drive.image(), kFirst, 100);
  int64_t last = -1;
  const std::string data = readAll(stream, 65536, &last);
  CHECK_EQ(last, int64_t{0});
  CHECK_EQ(data.size(), static_cast<size_t>(100 * kPayload));
  for (int s = 0; s < 100; s++) CHECK(s == 0 || s == 40 || s == 99 ? sectorIsZero(data, s) : sectorIsGood(data, s));
}

TEST(stream_gets_past_long_damage_with_few_tries) {
  // 4 seconds of it. A drive takes seconds over each sector it can't read.
  test::FakeDrive drive(patternDisc(kFirst + 1000));
  for (int s = 100; s < 400; s++) drive.unreadable.insert(kFirst + s);
  vcd::DiscStream stream(drive.image(), kFirst, 1000);
  const std::string data = readAll(stream, 65536);
  CHECK_EQ(data.size(), static_cast<size_t>(1000 * kPayload));
  CHECK(drive.failedReads <= 20);
  for (int s = 0; s < 100; s++) CHECK(sectorIsGood(data, s));
  for (int s = 100; s < 400; s++) CHECK(sectorIsZero(data, s));
  for (int s = 400 + 32; s < 1000; s++) CHECK(sectorIsGood(data, s));  // at most 32 good ones passed over
}

TEST(stream_gets_past_scattered_damage_with_few_tries) {
  // A scratch across the disc, back at every turn, for 40 seconds of video.
  test::FakeDrive drive(patternDisc(kFirst + 4000));
  for (int s = 500; s < 3500; s += 10) drive.unreadable.insert(kFirst + s);
  vcd::DiscStream stream(drive.image(), kFirst, 4000);
  int64_t last = -1;
  const std::string data = readAll(stream, 65536, &last);
  CHECK_EQ(last, int64_t{0});
  CHECK_EQ(data.size(), static_cast<size_t>(4000 * kPayload));
  CHECK(drive.failedReads <= 90);  // of the 300, and twice for each if it's come upon unawares
  for (int s = 0; s < 500; s++) CHECK(sectorIsGood(data, s));
  for (int s = 3500 + 32; s < 4000; s++) CHECK(sectorIsGood(data, s));
  // Where it's all clear again, it's read many at a time.
  CHECK(drive.reads < 1400);

  // Few and far between, they cost nothing but themselves.
  test::FakeDrive other(patternDisc(kFirst + 1000));
  for (int s = 0; s < 1000; s += 50) other.unreadable.insert(kFirst + s);
  vcd::DiscStream good(other.image(), kFirst, 1000);
  const std::string rest = readAll(good, 65536);
  for (int s = 0; s < 1000; s++) CHECK(s % 50 == 0 ? sectorIsZero(rest, s) : sectorIsGood(rest, s));
}

TEST(stream_ends_when_nothing_more_can_be_read) {
  // Not every drive says there's no disc in it any more, and one that does is
  // asked again for 2 seconds: it may not have noticed it yet.
  for (const bool says : {true, false}) {
    test::FakeDrive drive(patternDisc(kFirst + 3000));
    vcd::DiscStream stream(drive.image(), kFirst, 3000);
    std::vector<char> buf(65536);
    for (int i = 0; i < 10; i++) CHECK(stream.read(buf.data(), buf.size()) > 0);
    if (says) {
      drive.ejected = true;
    } else {
      for (int s = 0; s < 3000; s++) drive.unreadable.insert(kFirst + s);
    }
    int64_t last = 0;
    const std::string rest = readAll(stream, buf.size(), &last);
    CHECK_EQ(last, int64_t{-1});
    CHECK(rest.size() < size_t{1000} * kPayload);
    CHECK(drive.failedReads <= 40);
    const int before = drive.reads;
    CHECK_EQ(stream.read(buf.data(), buf.size()), int64_t{-1});  // and stays that way
    CHECK_EQ(drive.reads, before + 1);
  }
}

TEST(drive_patience) {
  using Code = vcd::DiscError::Code;
  constexpr Code kReady = Code::DriveNotReady, kNone = Code::NoDisc, kScratch = Code::DriveUnreadable;
  const auto at = [](double seconds) {
    using Clock = vcd::DrivePatience::Clock;
    return Clock::time_point() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
  };
  {
    // Getting ready takes up to 20 seconds, for all the reads that wait.
    vcd::DrivePatience p;
    for (double t = 0; t < 20; t += 0.25) CHECK(p.has(kReady, at(t)));
    CHECK(!p.has(kReady, at(20)));
    p.begin(at(20.1));  // the next read
    CHECK(!p.has(kReady, at(20.2)));
    p.begin(at(40));  // some time later: the user has done something about it
    CHECK(p.has(kReady, at(40.1)));
  }
  {
    // That there's no disc is believed after 2 seconds of nothing else...
    vcd::DrivePatience p;
    CHECK(p.has(kNone, at(0)));
    CHECK(p.has(kNone, at(1.9)));
    CHECK(!p.has(kNone, at(2)));
  }
  {
    // ...not when it's said now and then by one that's getting ready.
    vcd::DrivePatience p;
    CHECK(p.has(kNone, at(0)));
    CHECK(p.has(kNone, at(1.5)));
    CHECK(p.has(kReady, at(3)));
    CHECK(p.has(kNone, at(7)));
    CHECK(p.has(kReady, at(8)));
    CHECK(p.has(kNone, at(12)));
    CHECK(p.has(kReady, at(16)));
    CHECK(!p.has(kNone, at(20)));  // 20 seconds in all, though
  }
  {
    // However long each answer takes.
    vcd::DrivePatience p;
    for (int t = 0; t < 40; t += 10) CHECK(p.has(kReady, at(t)));
    CHECK(!p.has(kReady, at(40)));
    vcd::DrivePatience q;
    CHECK(q.has(kNone, at(6)));
    CHECK(!q.has(kNone, at(12)));
  }
  {
    // The computer is suspended again just then, for an hour.
    vcd::DrivePatience p;
    CHECK(p.has(kReady, at(0)));
    CHECK(p.has(kReady, at(3600)));
    CHECK(p.has(kReady, at(3610)));
  }
  {
    // A scratch is no refusal, and the time it takes isn't one's either...
    vcd::DrivePatience p;
    for (int t = 0; t < 600; t += 6) {
      CHECK(!p.has(kScratch, at(t)));
      CHECK(p.has(kReady, at(t + 0.1)));
    }
    // ...not even when the drive resets over it, after seconds, and then has
    // to get ready.
    vcd::DrivePatience r;
    for (int sector = 0; sector < 50; sector++) {  // more than are ever tried in a row
      const int t = sector * 6;
      CHECK(!r.has(kScratch, at(t)));
      CHECK(r.has(kReady, at(t + 4)));
      CHECK(r.has(kReady, at(t + 4.25)));
    }
    // ...but it's no sign of getting ready: the 20 seconds go on after it.
    vcd::DrivePatience q;
    for (double t = 0; t < 15; t += 0.25) CHECK(q.has(kReady, at(t)));
    CHECK(!q.has(kScratch, at(18)));
    q.begin(at(18.1));
    for (double t = 18.25; t < 22; t += 0.25) CHECK(q.has(kReady, at(t)));
    CHECK(!q.has(kReady, at(25)));
    q.reset();  // it has read something
    CHECK(q.has(kReady, at(26)));
  }
  {
    // For whom read errors may be passing ones.
    vcd::DrivePatience p{std::chrono::seconds(10)};
    for (double t = 0; t < 12; t += 0.25) CHECK(p.has(kReady, at(t)));
    for (double t = 12; t < 22; t += 0.25) CHECK(p.has(kScratch, at(t)));
    CHECK(!p.has(kScratch, at(22)));
  }
}

TEST(stream_waits_for_a_drive_to_get_ready) {
  // As it has to after the computer was suspended: nothing is lost.
  test::FakeDrive drive(patternDisc(kFirst + 100));
  vcd::DiscStream stream(drive.image(), kFirst, 100);
  std::vector<char> buf(20 * kPayload);
  CHECK_EQ(stream.read(buf.data(), buf.size()), int64_t{16 * kPayload});
  drive.notReady = 2;
  const std::string rest = readAll(stream, buf.size());
  CHECK_EQ(rest.size(), static_cast<size_t>(84 * kPayload));
  for (size_t i = 0; i < rest.size(); i++) CHECK(rest[i] == expectedByte(16 * kPayload + static_cast<int64_t>(i)));
  CHECK_EQ(drive.failedReads, 2);

  // Stop, or going on to something else, doesn't wait for it.
  CHECK(stream.seek(0));
  drive.notReady = 1000;
  const int before = drive.reads;
  drive.onRead = [&]() {
    if (drive.reads == before + 2) stream.cancel();
  };
  CHECK_EQ(stream.read(buf.data(), buf.size()), int64_t{-1});
  CHECK_EQ(drive.reads, before + 2);
}

TEST(stream_reads_again_after_seeking_out_of_damage) {
  test::FakeDrive drive(patternDisc(kFirst + 200));
  for (int s = 50; s < 90; s++) drive.unreadable.insert(kFirst + s);
  vcd::DiscStream stream(drive.image(), kFirst, 200);
  std::vector<char> buf(65536);
  CHECK(stream.seek(int64_t{50} * kPayload));
  CHECK(stream.read(buf.data(), buf.size()) > 0);
  drive.unreadable.clear();  // wiped clean
  CHECK(stream.seek(int64_t{50} * kPayload));
  const std::string data = readAll(stream, 65536);
  for (int s = 50; s < 200; s++) {
    CHECK(std::memcmp(data.data() + (s - 50) * kPayload, drive.disc.form1Payload(kFirst + s), kPayload) == 0);
  }
}

TEST(stream_of_an_image_ends_at_a_read_error) {
  // No drive, no scratches: the .bin is shorter than its disc.
  test::TempDir dir;
  patternDisc(kFirst + 60).save(dir.file("d.bin"), 0, kFirst + 20);
  vcd::DiscImage image;
  image.files = {dir.file("d.bin")};
  image.regions.push_back(vcd::ImageRegion{0, 0, 0, kFirst + 60});
  // Everything there is gets played, however much is asked for at once.
  for (const uint64_t request : {uint64_t{777}, uint64_t{2324}, uint64_t{65536}, uint64_t{1000000}}) {
    vcd::DiscStream stream(image, kFirst, 60);
    int64_t last = 0;
    const std::string data = readAll(stream, request, &last);
    CHECK_EQ(last, int64_t{-1});
    CHECK_EQ(data.size(), static_cast<size_t>(20 * kPayload));
    for (int s = 0; s < 20; s++) CHECK(sectorIsGood(data, s));
  }
}

TEST(stream_can_be_cancelled) {
  test::FakeDrive drive(patternDisc(kFirst + 2000));
  for (int s = 0; s < 2000; s++) drive.unreadable.insert(kFirst + s);
  vcd::DiscStream stream(drive.image(), kFirst, 2000);
  // Stop pressed while the drive is at its third unreadable sector.
  drive.onRead = [&]() {
    if (drive.reads == 3) stream.cancel();
  };
  std::vector<char> buf(65536);
  CHECK_EQ(stream.read(buf.data(), buf.size()), int64_t{-1});
  CHECK_EQ(drive.reads, 3);
  CHECK_EQ(stream.read(buf.data(), buf.size()), int64_t{-1});
  CHECK_EQ(drive.reads, 3);
}

TEST(mpeg_time_behind_a_postgap_takes_few_reads) {
  // Tracks end with 2 seconds or more of empty sectors: finding the last
  // pack from the end must not take a drive one step back per sector.
  test::Image image(400);
  for (int s = 0; s < 400; s++) image.stamp(s, s);
  const uint8_t pack[] = {0, 0, 1, 0xBA, 0x21, 0, 1, 0, 1, 0, 0, 0};  // MPEG-1, SCR 0
  std::memcpy(image.form1Payload(100), pack, sizeof(pack));
  test::FakeDrive drive(std::move(image));
  vcd::CdxaReader reader = vcd::CdxaReader::open(drive.image());
  const vcd::StreamRef stream{0, 400};
  vcd::ScrFinder times(reader);
  CHECK_EQ(times.near(stream, 399, true).value_or(-1), 0.0);
  CHECK(drive.reads <= 20);
  CHECK_EQ(times.near(stream, 90).value_or(-1), 0.0);
  CHECK(!times.near(stream, 101).has_value());       // nothing after it
  CHECK(!times.near(stream, 99, true).has_value());  // nor before
  CHECK(!times.near(stream, 400).has_value());       // outside the stream

  // A scratch near the timestamp doesn't hide it, one in the way does.
  drive.unreadable = {97, 105};
  CHECK_EQ(vcd::ScrFinder(reader).near(stream, 98).value_or(-1), 0.0);
  CHECK_EQ(vcd::ScrFinder(reader).near(stream, 102, true).value_or(-1), 0.0);
  CHECK(!vcd::ScrFinder(reader).near(stream, 95).has_value());
  CHECK(!vcd::ScrFinder(reader).near(stream, 110, true).has_value());
}

TEST(mpeg_times_are_not_worth_waiting_for_a_scratched_disc) {
  // Chapters all over a disc, each with its timestamp and a scratch behind it.
  test::Image image(400);
  const uint8_t pack[] = {0, 0, 1, 0xBA, 0x21, 0, 1, 0, 1, 0, 0, 0};
  test::FakeDrive drive(std::move(image));
  for (int s = 0; s < 400; s += 20) {
    std::memcpy(drive.disc.form1Payload(s), pack, sizeof(pack));
    drive.unreadable.insert(s + 3);
  }
  vcd::CdxaReader reader = vcd::CdxaReader::open(drive.image());
  const vcd::StreamRef stream{0, 400};
  vcd::ScrFinder times(reader);
  for (int s = 0; s < 400; s += 20) CHECK_EQ(times.near(stream, s).value_or(-1), 0.0);
  CHECK_EQ(drive.failedReads, 0);  // the scratches were never in the way

  // Now the chapters can't be read themselves. Seconds for each, on a drive.
  for (int s = 0; s < 400; s += 20) drive.unreadable.insert(s);
  for (int s = 0; s < 400; s += 20) CHECK(!times.near(stream, s).has_value());
  CHECK_EQ(drive.failedReads, 3);

  // An image that lacks the end of its disc says so at once, however often.
  test::TempDir dir;
  drive.disc.save(dir.file("d.bin"), 0, 100);
  vcd::DiscImage cut;
  cut.files = {dir.file("d.bin")};
  cut.regions.push_back(vcd::ImageRegion{0, 0, 0, 400});
  vcd::CdxaReader file = vcd::CdxaReader::open(cut);
  vcd::ScrFinder inFile(file);
  for (int s = 380; s >= 0; s -= 20) CHECK_EQ(inFile.near(stream, s).has_value(), s < 100);
}
