// PlaceTracker: where a disc is, for going on from there another time.

#include <map>
#include <optional>
#include <vector>

#include "PlaceTracker.h"
#include "TestSupport.h"

using vcd::Place;
using vcd::PlaceTracker;
using Kind = vcd::PbcEngine::State::Kind;

namespace {

// Track n is at lba n*100000 and lasts 600 seconds; but the last one, 4, is
// damaged at its end, so there's no telling, and 5 is a short one. A segment
// is anywhere else.
std::map<int, vcd::StreamRef> videos() {
  return {{2, {200000, 45000, 600}}, {3, {300000, 45000, 600}}, {4, {400000, 45000, -1}}, {5, {500000, 4500, 60}}};
}

std::optional<vcd::PbcEngine::ResumePoint> track(int n) {
  vcd::PbcEngine::ResumePoint p;
  p.streamLba = n * 100000;
  p.streamSectors = n == 5 ? 4500 : 45000;
  p.plainTrack = n;
  return p;
}

// Track 3 has one in its middle, after 400 seconds, and one there's no time
// for.
std::vector<vcd::EntriesEntry> chapters() {
  std::vector<vcd::EntriesEntry> c(2);
  c[0].track = c[1].track = 3;
  c[0].isoLba = 300000 + 22500;
  c[0].trackSeconds = 400;
  c[1].isoLba = 300000 + 40500;
  return c;
}

struct Tracker : PlaceTracker {
  Tracker() : PlaceTracker(videos(), chapters()) {}

  // The engine's order isn't always the same.
  void load(int n, double start = 0) {
    onLoading(track(n), start);
    onState(Kind::Playing);
  }
  void play(int n, double to, double start = 0) {
    load(n, start);
    onOpened();
    onPosition(to);
  }
  void menu(bool picture = true) {
    onState(Kind::Menu);
    if (!picture) return;
    onLoading(std::nullopt, 0);
    onOpened();
    onPosition(0);
  }
  void stopUnasked() {
    onCutShort();
    onUserActed();
    onState(Kind::Stopped);
  }

  int at() const { return place() ? place()->point.plainTrack : 0; }
  double seconds() const { return place() ? place()->seconds : -1; }
  bool kept() const { return place() && place()->isWorthKeeping(); }
};

}  // namespace

TEST(place_in_a_video) {
  Tracker t;
  CHECK(!t.place());
  t.play(2, 10);
  CHECK_EQ(t.at(), 2);
  CHECK(!t.kept());  // hardly begun
  t.onPosition(300);
  CHECK(t.kept());
  CHECK_EQ(t.seconds(), 300.0);
  t.onPosition(580);  // the credits
  CHECK(!t.kept());
  t.onPosition(570);
  CHECK(t.kept());
  t.play(5, 31);  // too short to matter
  CHECK(!t.kept());
}

TEST(place_in_a_video_that_is_damaged_at_its_end) {
  // Its length isn't known, and its size is only a hint: 45000 sectors are
  // some 600 seconds.
  Tracker t;
  t.play(4, 300);
  CHECK(t.kept());
  for (const double at : {590.0, 900.0}) {
    t.onPosition(at);
    CHECK(t.kept());
  }
  t.onOver();
  CHECK(!t.kept());
}

TEST(place_in_a_video_played_from_a_chapter_on) {
  Tracker t;
  vcd::PbcEngine::ResumePoint p;
  p.streamLba = 300000 + 22500;
  p.streamSectors = 22500;
  t.onState(Kind::Playing);
  t.onLoading(p, 0);
  t.onOpened();
  t.onPosition(150);
  CHECK(t.kept());
  t.onPosition(180);  // of 200
  CHECK(!t.kept());
  // Its size says 60 seconds, too short to matter.
  p.streamLba = 300000 + 40500;
  p.streamSectors = 4500;
  t.onLoading(p, 0);
  t.onOpened();
  t.onPosition(40);
  CHECK(!t.kept());
}

TEST(place_in_the_only_video_that_cannot_be_opened) {
  for (const double from : {300.0, 20.0}) {
    Tracker t;
    t.onStart();
    t.load(2, from);
    t.onFailed();
    t.onState(Kind::End);
    t.onUserActed();  // Play, once more
    CHECK_EQ(t.seconds(), from);
    CHECK(t.kept());
    CHECK(t.place()->cutShort);
  }
}

TEST(no_place_at_the_very_end_of_a_video) {
  // It's over, but the disc only waits there for a key.
  Tracker t;
  t.play(2, 600);
  t.onOver();
  CHECK(!t.kept());
  t.onPlayingAgain();
  t.onPosition(100);
  CHECK(t.kept());
  t.onOver();
  t.stopUnasked();  // a film of two discs: the second is put in
  CHECK(!t.kept());
}

TEST(no_place_in_a_video_that_had_to_go) {
  // Next, to a list that has nothing to show.
  Tracker t;
  t.play(2, 300);
  t.onUserActed();
  t.onState(Kind::Playing);
  t.onUnloaded();
  CHECK(!t.place());
}

TEST(no_place_in_a_menu_or_at_the_end) {
  Tracker t;
  t.play(2, 300);
  t.menu(/*picture=*/false);  // over the film's last picture
  CHECK(!t.place());
  t.play(2, 300);
  t.menu();
  CHECK(!t.place());
  t.play(3, 600);
  t.onState(Kind::End);
  CHECK(!t.place());
  // Going back in it, there's one again.
  t.onState(Kind::Playing);
  t.onPosition(200);
  CHECK_EQ(t.at(), 3);
  CHECK(t.kept());
  t.onUserActed();
  t.onState(Kind::Stopped);
  CHECK(!t.place());
}

TEST(place_in_a_video_being_opened) {
  Tracker t;
  t.load(2, 300);  // taken up again
  CHECK_EQ(t.seconds(), 300.0);
  CHECK(t.kept());
  t.onOpened();  // and still looked through for where to go on
  CHECK_EQ(t.seconds(), 300.0);
}

TEST(place_before_a_run_of_failures) {
  // Taken up again, but neither that video nor the ones after it can be read.
  Tracker t;
  t.load(2, 300);
  t.onFailed();
  for (const int n : {3, 4}) {
    t.load(n);
    CHECK_EQ(t.at(), 2);
    t.onFailed();
  }
  t.onState(Kind::End);
  CHECK_EQ(t.at(), 2);
  CHECK_EQ(t.seconds(), 300.0);
  CHECK(t.kept());
  // Play has the disc go on from there, if the user likes...
  t.onUserActed();
  CHECK_EQ(t.at(), 2);
  CHECK(t.place()->cutShort);
  // ...or somewhere else.
  t.play(3, 100);
  CHECK_EQ(t.at(), 3);
  CHECK(t.hasPlayed());
  // One that can be read ends it, too.
  t.load(4);
  t.onFailed();
  t.play(2, 40);
  CHECK_EQ(t.at(), 2);
}

TEST(disc_watched_to_its_unreadable_last_video) {
  Tracker t;
  t.onStart();
  t.play(3, 600, 300);
  t.load(4);
  t.onFailed();
  t.onState(Kind::End);
  CHECK(!t.kept());
  CHECK(!t.place()->cutShort);
  CHECK(t.hasPlayed());  // so that isn't the place known from before
}

TEST(nothing_has_played_yet) {
  // What's known from before holds until then, however little it says.
  Tracker t;
  CHECK(!t.hasPlayed());
  t.onStart();
  t.load(2, 20);
  CHECK(!t.hasPlayed());
  t.onFailed();
  t.onState(Kind::End);
  CHECK(!t.hasPlayed());
  t.onUserActed();
  t.onStart();
  t.load(2);
  t.onOpened();
  CHECK(t.hasPlayed());
  t.onStart();  // from its beginning, or a place, once more
  CHECK(!t.hasPlayed());
}

TEST(place_where_a_video_breaks_off) {
  Tracker t;
  t.play(2, 300);
  t.onFailed();
  CHECK_EQ(t.seconds(), 300.0);
  // The disc goes on: with the next video, if it can be read.
  t.load(3);
  CHECK_EQ(t.at(), 2);
  t.onOpened();
  CHECK_EQ(t.at(), 3);
  // With one after the other that can't, until the player gives up.
  t.play(2, 300);
  t.onFailed();
  for (const int n : {3, 4}) {
    t.load(n);
    t.onFailed();
  }
  t.stopUnasked();
  CHECK_EQ(t.at(), 2);
  CHECK_EQ(t.seconds(), 300.0);
  // Or to the disc's end, with nothing readable on the way.
  t.play(2, 300);
  t.onFailed();
  t.load(3);
  t.onFailed();
  t.onState(Kind::End);
  CHECK_EQ(t.at(), 2);
  CHECK(t.kept());
  // Or there's nothing more: an image that is cut short has been seen, then.
  t.play(2, 300);
  t.onFailed();
  t.onState(Kind::End);
  CHECK(!t.place());
}

TEST(going_back_in_a_video_that_broke_off) {
  Tracker t;
  t.play(2, 300);
  t.onFailed();
  t.onPlayingAgain();
  t.onPosition(100);
  CHECK_EQ(t.seconds(), 100.0);
  t.onPosition(200);
  CHECK_EQ(t.seconds(), 200.0);
}

TEST(place_after_a_menu_that_cannot_be_read) {
  Tracker t;
  t.onState(Kind::Menu);
  t.onLoading(std::nullopt, 0);
  t.onFailed();
  CHECK(!t.place());
  t.load(3, 40);
  CHECK_EQ(t.at(), 3);
  t.onFailed();
  t.load(4);
  CHECK_EQ(t.at(), 3);
}

TEST(place_of_a_disc_that_was_cut_short) {
  Tracker t;
  for (const double at : {0.0, 5.0, 300.0, 599.0}) {
    t.play(2, at);
    t.stopUnasked();
    CHECK_EQ(t.at(), 2);
    CHECK_EQ(t.seconds(), at);
    CHECK(t.kept());
    CHECK(t.place()->cutShort);
  }
  // Stop doesn't change that, nor looking for the disc once more in vain.
  t.onUserActed();
  t.onState(Kind::Stopped);
  t.stopUnasked();
  CHECK_EQ(t.at(), 2);
  CHECK(t.kept());
  // Until the disc is started over, if only to a menu without a picture...
  Tracker other;
  other.play(2, 300);
  other.stopUnasked();
  other.onStart();
  other.menu(/*picture=*/false);
  CHECK(!other.place());
  // ...or something plays: the same place, to begin with.
  t.load(2, 599);
  CHECK(!t.place()->cutShort);
  CHECK(!t.kept());
  t.play(5, 3);
  t.stopUnasked();
  CHECK_EQ(t.at(), 5);
  CHECK(t.kept());
  // Not in a menu, nor for a picture or a short clip.
  t.menu();
  t.stopUnasked();
  CHECK(!t.place());
  vcd::PbcEngine::ResumePoint clip;
  clip.streamLba = 1000;
  clip.streamSectors = 600;
  t.onLoading(clip, 0);
  t.onState(Kind::Playing);
  t.onOpened();
  t.stopUnasked();
  CHECK(!t.kept());
  // A long one is as good as a video.
  clip.streamSectors = 45000;
  t.onLoading(clip, 0);
  t.onState(Kind::Playing);
  t.onOpened();
  t.onPosition(300);
  t.stopUnasked();
  CHECK(t.kept());
}
