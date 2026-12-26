// PbcEngine navigation over synthetic PSD/LOT data, with a fake player and
// timers standing in for mpv and QTimer.

#include <map>
#include <optional>

#include "PbcEngine.h"
#include "TestSupport.h"

using vcd::PbcEngine;
using vcd::RemoteButton;
using vcd::TimerId;

namespace {

// Descriptors live in fixed 64-byte slots, so slot k is PSD offset k*64,
// i.e. offset field value k*8 (PSD offsets are in units of 8 bytes).
class PsdBuilder {
 public:
  static constexpr uint16_t kNone = 0xffff;
  static uint16_t slot(int k) { return static_cast<uint16_t>(k * 8); }

  struct Selection {
    int item = 0;  // item id (2..99 = track)
    std::vector<uint16_t> choices;
    int bsn = 1;
    int totime = 255;
    int loop = 1;
    uint16_t timeout = kNone, next = kNone, prev = kNone, ret = kNone, def = kNone;
  };
  struct Playlist {
    std::vector<int> items;
    int wait = 0;
    uint16_t next = kNone, prev = kNone, ret = kNone;
  };

  void selection(int k, const Selection& s) {
    uint8_t* p = at(k);
    p[0] = 0x18;
    p[2] = static_cast<uint8_t>(s.choices.size());
    p[3] = static_cast<uint8_t>(s.bsn);
    test::putBe16(p + 6, s.prev);
    test::putBe16(p + 8, s.next);
    test::putBe16(p + 0x0a, s.ret);
    test::putBe16(p + 0x0c, s.def);
    test::putBe16(p + 0x0e, s.timeout);
    p[0x10] = static_cast<uint8_t>(s.totime);
    p[0x11] = static_cast<uint8_t>(s.loop);
    test::putBe16(p + 0x12, static_cast<uint16_t>(s.item));
    for (size_t i = 0; i < s.choices.size(); i++) test::putBe16(p + 0x14 + i * 2, s.choices[i]);
  }

  void playlist(int k, const Playlist& l) {
    uint8_t* p = at(k);
    p[0] = 0x10;
    p[1] = static_cast<uint8_t>(l.items.size());
    test::putBe16(p + 4, l.prev);
    test::putBe16(p + 6, l.next);
    test::putBe16(p + 8, l.ret);
    p[0x0c] = static_cast<uint8_t>(l.wait);
    for (size_t i = 0; i < l.items.size(); i++) test::putBe16(p + 0x0e + i * 2, static_cast<uint16_t>(l.items[i]));
  }

  void end(int k) { at(k)[0] = 0x1f; }

  std::vector<uint8_t> psd;

  // LOT with list 1 -> slot 0.
  static std::vector<uint8_t> lot(uint16_t list1 = 0) {
    std::vector<uint8_t> l(65536, 0xff);
    test::putBe16(l.data() + 2, list1);
    return l;
  }

 private:
  uint8_t* at(int k) {
    if (psd.size() < static_cast<size_t>(k + 1) * 64) psd.resize(static_cast<size_t>(k + 1) * 64, 0);
    return psd.data() + static_cast<size_t>(k) * 64;
  }
};

struct FakeHost : vcd::IPlaybackSink, vcd::ITimerHost {
  std::vector<int> loadedTracks;  // track number of every loadAndPlay
  int stops = 0;
  struct Pending {
    int64_t ms;
    std::function<void()> cb;
  };
  std::map<TimerId, Pending> timers;

  int64_t lastLba = -1, lastSectors = 0;
  double lastStart = 0;
  void loadAndPlay(int64_t lba, int64_t sectors, double startSeconds) override {
    loadedTracks.push_back(static_cast<int>(lba / 1000));
    lastLba = lba;
    lastSectors = sectors;
    lastStart = startSeconds;
  }
  int plays = 0;
  void play() override { plays++; }
  void pause() override {}
  void stop() override { stops++; }
  bool still = false;
  bool showsStill() const override { return still; }
  void scheduleTimeout(TimerId id, int64_t ms, std::function<void()> cb) override { timers[id] = {ms, std::move(cb)}; }
  void cancelTimeout(TimerId id) override { timers.erase(id); }

  bool has(TimerId id) const { return timers.count(id) != 0; }
  void fire(TimerId id) {
    auto it = timers.find(id);
    CHECK(it != timers.end());
    const std::function<void()> cb = std::move(it->second.cb);
    timers.erase(it);
    cb();
  }
  int lastTrack() const { return loadedTracks.empty() ? -1 : loadedTracks.back(); }
};

// Tracks 2..40 exist, track N at lba N*1000.
std::map<int, vcd::StreamRef> tracks() {
  std::map<int, vcd::StreamRef> t;
  for (int n = 2; n <= 40; n++) t[n] = vcd::StreamRef{n * 1000, 10};
  return t;
}

// Chapters: track 2 at its start and 4 sectors in, track 3 at its start.
vcd::EntriesFile entries() {
  vcd::EntriesFile e;
  // The first two have known start times, the last one doesn't.
  e.entries = {{.track = 2, .isoLba = 2000, .trackSeconds = 0},
               {.track = 2, .isoLba = 2004, .trackSeconds = 2.5},
               {.track = 3, .isoLba = 3004}};
  return e;
}

struct Engine {
  FakeHost host;
  PbcEngine engine;
  explicit Engine(const PsdBuilder& b, std::vector<uint8_t> lot = PsdBuilder::lot())
      : engine(vcd::VcdInfo{}, entries(), std::move(lot), b.psd, tracks(), {}, &host, &host) {}
};

// A disc without PBC (no LOT/PSD): plays its tracks in order.
struct PlainEngine {
  explicit PlainEngine(std::map<int, vcd::StreamRef> videoTracks = tracks()) : tracks_(std::move(videoTracks)) {}

  std::map<int, vcd::StreamRef> tracks_;
  FakeHost host;
  PbcEngine engine{vcd::VcdInfo{}, entries(), {}, {}, tracks_, {}, &host, &host};
};

using Kind = PbcEngine::State::Kind;
using ItemEnd = PbcEngine::ItemEnd;

}  // namespace

TEST(nos0_selection_goes_to_timeout_list_on_eof) {
  // "Play this, then go there" nodes: nos=0, totime=0, only timeoutOfs set.
  PsdBuilder b;
  b.selection(0, {.item = 2, .totime = 0, .timeout = PsdBuilder::slot(1)});
  b.selection(1, {.item = 3, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  CHECK_EQ(e.host.lastTrack(), 2);
  CHECK(e.engine.state().kind == Kind::Playing);
  e.engine.onEof();
  CHECK_EQ(e.host.lastTrack(), 3);
  CHECK(e.engine.state().kind == Kind::Menu);
}

TEST(selection_timeout_starts_after_item_finishes) {
  PsdBuilder b;
  b.selection(
      0,
      {.item = 2, .choices = {PsdBuilder::slot(1), PsdBuilder::slot(1)}, .totime = 5, .timeout = PsdBuilder::slot(1)});
  b.selection(1, {.item = 3, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  CHECK(!e.host.has(TimerId::Navigation));  // not while the item is still playing
  e.engine.onEof();
  CHECK(e.host.has(TimerId::Navigation));
  CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{5000});
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.lastTrack(), 3);
}

TEST(selection_loop_0_replays_item_until_a_choice) {
  // 0 is "for ever" (vcdimager's manual, libvcd, VLC), 127 just 127 times.
  PsdBuilder b;
  b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(1)}, .totime = 0, .loop = 0, .timeout = PsdBuilder::slot(2)});
  b.playlist(1, {.items = {3}});
  b.playlist(2, {.items = {4}});
  Engine e(b);
  e.engine.start();
  for (int i = 0; i < 200; i++) e.engine.onEof();
  CHECK_EQ(e.host.loadedTracks.size(), size_t{201});
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.lastTrack(), 3);
}

TEST(selection_does_not_replay_a_still_picture) {
  // It's there already: showing it again would only make it flicker.
  for (const int loop : {0, 5, 127}) {
    PsdBuilder b;
    b.selection(
        0, {.item = 2, .choices = {PsdBuilder::slot(2)}, .totime = 0, .loop = loop, .timeout = PsdBuilder::slot(1)});
    b.playlist(1, {.items = {3}});
    b.playlist(2, {.items = {4}});
    Engine e(b);
    e.engine.start();
    e.engine.onEof(ItemEnd::Still);
    if (loop != 0) {
      // It stays for as long as its plays would have taken. Then the wait (0
      // here).
      CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{1000} * (loop - 1));
      e.host.fire(TimerId::Navigation);
      CHECK((e.host.loadedTracks == std::vector<int>{2, 3}));
      continue;
    }
    // For ever: the wait never comes, the menu stays open.
    CHECK((e.host.loadedTracks == std::vector<int>{2}));
    CHECK(!e.host.has(TimerId::Navigation));
    CHECK(e.engine.state().kind == Kind::Menu);
    e.engine.onRemoteButton(RemoteButton::Number, 1);
    CHECK_EQ(e.host.lastTrack(), 4);
  }
}

TEST(menu_without_its_picture_can_be_chosen_from) {
  // Whether that can't be read or isn't on the disc at all, there's the time
  // a still one would give, even with no wait: a menu that times out to
  // itself would spin otherwise, one that goes on would be passed over.
  constexpr int kMissing = 99;
  for (const int item : {2, kMissing}) {
    for (const int loop : {0, 1, 5}) {
      for (const bool choose : {true, false}) {
        PsdBuilder b;
        b.selection(0, {.item = item,
                        .choices = {PsdBuilder::slot(2)},
                        .totime = 0,
                        .loop = loop,
                        .timeout = PsdBuilder::slot(1)});
        b.playlist(1, {.items = {3}});
        b.playlist(2, {.items = {4}});
        Engine e(b);
        e.engine.start();
        if (item != kMissing) e.engine.onEof(ItemEnd::Unplayable);
        CHECK(e.engine.state().kind == Kind::Menu);
        CHECK_EQ(e.host.has(TimerId::Navigation), loop != 0);  // 0: for ever, open until a choice
        if (choose) {
          e.engine.onRemoteButton(RemoteButton::Number, 1);
          CHECK_EQ(e.host.lastTrack(), 4);
        } else if (loop != 0) {
          CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{1000} * loop);
          e.host.fire(TimerId::Navigation);
          CHECK_EQ(e.host.lastTrack(), 3);
        }
      }
    }
  }
}

TEST(selection_with_nothing_to_choose_moves_on) {
  // "Play this, then go there": looping for ever would be a dead end, and
  // what can't be played has no time of its own.
  for (const int loop : {0, 1}) {
    for (const ItemEnd how : {ItemEnd::Played, ItemEnd::Unplayable}) {
      PsdBuilder b;
      b.selection(0, {.item = 2, .totime = 0, .loop = loop, .timeout = PsdBuilder::slot(1)});
      b.selection(1, {.item = 99, .totime = 0, .loop = loop, .timeout = PsdBuilder::slot(2)});  // not on the disc
      b.playlist(2, {.items = {3}});
      Engine e(b);
      e.engine.start();
      e.engine.onEof(how);
      CHECK_EQ(e.host.lastTrack(), 3);
    }
  }
}

TEST(page_that_waits_for_next_keeps_playing) {
  // Nothing to choose, but no time out either (255): with loop 0 its clip
  // goes on until Next is pressed.
  PsdBuilder b;
  b.selection(0, {.item = 2, .totime = 255, .loop = 0, .next = PsdBuilder::slot(1)});
  b.playlist(1, {.items = {3}});
  Engine e(b);
  e.engine.start();
  for (int i = 0; i < 5; i++) e.engine.onEof();
  CHECK((e.host.loadedTracks == std::vector<int>{2, 2, 2, 2, 2, 2}));
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 3);
}

TEST(selection_loop_replays_item) {
  PsdBuilder b;
  b.selection(0, {.item = 2, .totime = 0, .loop = 2, .timeout = PsdBuilder::slot(1)});
  b.selection(1, {.item = 3, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  e.engine.onEof();
  CHECK_EQ(e.host.lastTrack(), 2);  // second play
  e.engine.onEof();
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onEof();  // a stray EOF on the menu must not replay or jump
  CHECK_EQ(e.host.loadedTracks.size(), size_t{3});
}

TEST(playlist_waits_after_every_item) {
  // "Time in seconds to wait after each playback of <play-item>"
  // (vcdimager's manual): how a slide show is made.
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3, 4}, .wait = 2, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 5, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  for (const int track : {2, 3, 4}) {
    CHECK_EQ(e.host.lastTrack(), track);
    e.engine.onEof(ItemEnd::Still);
    CHECK_EQ(e.host.lastTrack(), track);
    CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{2000});
    e.host.fire(TimerId::Navigation);
  }
  CHECK_EQ(e.host.lastTrack(), 5);  // once each: on to the menu right after the last wait
}

TEST(playlist_without_a_wait_plays_straight_through) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3}, .wait = 0, .next = PsdBuilder::slot(1)});
  b.playlist(1, {.items = {4, 5}, .wait = 255, .next = PsdBuilder::slot(0)});  // stays after the last
  Engine e(b);
  e.engine.start();
  for (int i = 0; i < 6; i++) e.engine.onEof();
  CHECK((e.host.loadedTracks == std::vector<int>{2, 3, 4, 5}));
  CHECK(!e.host.has(TimerId::Navigation));
  CHECK(e.engine.state().kind == Kind::Playing);
}

TEST(playlist_item_that_plays_nothing_is_a_pause) {
  PsdBuilder b;
  b.playlist(0, {.items = {0, 99, 2}, .wait = 3, .next = PsdBuilder::slot(0)});  // 99: no such track, skipped
  Engine e(b);
  e.engine.start();
  CHECK(e.host.loadedTracks.empty());
  CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{3000});
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.lastTrack(), 2);

  // Likewise a list without any.
  PsdBuilder empty;
  empty.playlist(0, {.items = {}, .wait = 10, .next = PsdBuilder::slot(1)});
  empty.playlist(1, {.items = {4}});
  Engine none(empty);
  none.engine.start();
  CHECK_EQ(none.host.timers[TimerId::Navigation].ms, int64_t{10000});
  none.host.fire(TimerId::Navigation);
  CHECK_EQ(none.host.lastTrack(), 4);
}

TEST(what_plays_stops_for_a_node_with_nothing_to_show) {
  // Return from a track to a menu whose picture is missing (or that has
  // none): the track must not go on behind it...
  PsdBuilder b;
  b.playlist(0, {.items = {2}, .next = PsdBuilder::slot(1), .ret = PsdBuilder::slot(1)});
  b.selection(1, {.item = 99, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  e.engine.onRemoteButton(RemoteButton::Return);
  CHECK(e.engine.state().kind == Kind::Menu);
  CHECK_EQ(e.host.stops, 1);
  CHECK(!e.engine.resumePoint().has_value());

  // ...but if it's over, its last picture stays: that's what such menus are
  // meant to be chosen from.
  Engine over(b);
  over.engine.start();
  over.engine.onEof();
  CHECK(over.engine.state().kind == Kind::Menu);
  CHECK_EQ(over.host.stops, 0);

  // A still picture stays too, over yet or not, and its end isn't the
  // menu's own.
  Engine quick(b);
  quick.engine.start();
  quick.host.still = true;
  quick.engine.onRemoteButton(RemoteButton::Return);
  CHECK_EQ(quick.host.stops, 0);
  quick.engine.onEof(ItemEnd::Still);
  CHECK(quick.engine.state().kind == Kind::Menu);
  CHECK(!quick.host.has(TimerId::Navigation));
  // It does go when the disc ends.
  quick.engine.onRemoteButton(RemoteButton::Stop);
  CHECK_EQ(quick.host.stops, 1);
}

TEST(playlist_that_nothing_follows_is_the_end) {
  for (const int wait : {0, 5}) {
    PsdBuilder b;
    b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(1)}});
    b.playlist(1, {.items = {3}, .wait = wait, .ret = PsdBuilder::slot(0)});
    Engine e(b);
    const auto toTheEnd = [&]() {
      e.engine.onRemoteButton(RemoteButton::Number, 1);
      CHECK_EQ(e.host.lastTrack(), 3);
      e.engine.onEof();
      if (wait != 0) {
        CHECK(e.engine.state().kind == Kind::Playing);
        e.host.fire(TimerId::Navigation);
      }
      CHECK(e.engine.state().kind == Kind::End);
      CHECK(!e.engine.resumePoint().has_value());
    };
    e.engine.start();
    toTheEnd();
    CHECK_EQ(e.host.stops, 0);  // the last picture stays
    // Back in it: it isn't over, and then it is.
    e.engine.onPlayingAgain();
    CHECK(e.engine.state().kind == Kind::Playing);
    e.engine.onEof();
    CHECK(e.engine.state().kind == Kind::End);
    CHECK(!e.engine.isWaiting());
    // The menu is a key away, and Play starts over.
    e.engine.onRemoteButton(RemoteButton::Return);
    CHECK(e.engine.state().kind == Kind::Menu);
    toTheEnd();
    e.engine.onRemoteButton(RemoteButton::Play);
    CHECK(e.engine.state().kind == Kind::Menu);
    toTheEnd();
    e.engine.onRemoteButton(RemoteButton::Stop);
    CHECK(e.engine.state().kind == Kind::Stopped);
  }
}

TEST(any_list_that_nothing_follows_is_the_end) {
  // A play list that would wait for ever, an item with nothing to choose, and
  // a picture that would stay for ever.
  for (const int kind : {0, 1, 2, 3}) {
    PsdBuilder b;
    if (kind == 0) b.playlist(0, {.items = {2}, .wait = 255});
    if (kind != 0) b.selection(0, {.item = 2, .totime = kind == 1 ? 0 : 255, .loop = kind == 3 ? 0 : 1});
    Engine e(b);
    e.host.still = kind == 3;
    e.engine.start();
    CHECK(e.engine.state().kind == Kind::Playing);
    e.engine.onEof(kind == 3 ? ItemEnd::Still : ItemEnd::Played);
    CHECK(e.engine.state().kind == Kind::End);
    // As often as the user goes back in it.
    e.engine.onPlayingAgain();
    CHECK(e.engine.state().kind == Kind::Playing);
    e.engine.onEof(kind == 3 ? ItemEnd::Still : ItemEnd::Played);
    CHECK(e.engine.state().kind == Kind::End);
    e.engine.onRemoteButton(RemoteButton::Play);
    CHECK((e.host.loadedTracks == std::vector<int>{2, 2}));
  }
  // Not a menu, nor a page that waits for Next.
  PsdBuilder b;
  b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(1)}, .totime = 0});
  b.selection(1, {.item = 3, .totime = 255, .next = PsdBuilder::slot(0)});
  for (const int slot : {0, 1}) {
    Engine e(b, PsdBuilder::lot(PsdBuilder::slot(slot)));
    e.engine.start();
    e.engine.onEof();
    CHECK(e.engine.state().kind != Kind::End);
  }
}

TEST(previous_gets_past_a_track_that_cannot_be_read) {
  Engine e(PsdBuilder{}, {});
  e.engine.start();
  for (int i = 0; i < 3; i++) e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 5);
  e.engine.onRemoteButton(RemoteButton::Prev);
  e.engine.onEof(ItemEnd::Unplayable);
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onEof();  // this one plays, and forward it goes
  CHECK_EQ(e.host.lastTrack(), 4);
  e.engine.onEof(ItemEnd::Unplayable);
  CHECK_EQ(e.host.lastTrack(), 5);
  // The first one can't be read, and there's nothing before it.
  for (int i = 0; i < 3; i++) e.engine.onRemoteButton(RemoteButton::Prev);
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onEof(ItemEnd::Unplayable);
  CHECK_EQ(e.host.lastTrack(), 3);
}

TEST(playlist_skips_what_cannot_be_read) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3, 4}, .wait = 30, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 5, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  e.engine.onEof(ItemEnd::Unplayable);  // not 30 seconds of black
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onEof(ItemEnd::Unplayable);
  e.engine.onEof(ItemEnd::Unplayable);
  CHECK_EQ(e.host.lastTrack(), 5);
}

TEST(pause_holds_a_wait) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3}, .wait = 10, .next = PsdBuilder::slot(0)});
  Engine e(b);
  int changes = 0;
  e.engine.onWaitingChanged = [&]() { changes++; };
  e.engine.start();
  CHECK(!e.engine.isWaiting());
  e.engine.onEof(ItemEnd::Still);
  CHECK(e.engine.isWaiting());
  CHECK_EQ(changes, 1);
  e.engine.onRemoteButton(RemoteButton::Pause);  // to keep looking at the slide
  CHECK(!e.engine.isWaiting());
  CHECK(!e.host.has(TimerId::Navigation));
  CHECK_EQ(changes, 2);
  e.engine.onRemoteButton(RemoteButton::Play);
  CHECK(e.engine.isWaiting());
  CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{10000});
  e.host.fire(TimerId::Navigation);
  CHECK(!e.engine.isWaiting());
  CHECK_EQ(e.host.lastTrack(), 3);

  // Paused, the user goes back in the item and then to its end again: the
  // disc must not go on by itself.
  e.engine.onEof();
  e.engine.onRemoteButton(RemoteButton::Pause);
  e.engine.onPlayingAgain();
  e.engine.onEof();
  CHECK(!e.engine.isWaiting());
  CHECK(!e.host.has(TimerId::Navigation));
  e.engine.onEof();  // twice, even
  CHECK(!e.host.has(TimerId::Navigation));
  e.engine.onRemoteButton(RemoteButton::Play);
  CHECK(e.engine.isWaiting());
  CHECK(e.host.has(TimerId::Navigation));

  // Held, then something else is chosen: the wait is gone for good.
  e.engine.onEof(ItemEnd::Still);
  e.engine.onRemoteButton(RemoteButton::Pause);
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onRemoteButton(RemoteButton::Play);
  CHECK(!e.engine.isWaiting());
}

TEST(pause_holds_even_without_a_wait) {
  // The end of an item is reached under Pause by dragging the progress bar
  // there: what follows doesn't start by itself.
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3}, .wait = 0, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 4, .totime = 0, .timeout = PsdBuilder::slot(2)});
  b.playlist(2, {.items = {5}});
  Engine pbc(b);
  Engine plain(PsdBuilder{}, {});  // no menus: track after track, from 2 on
  for (Engine* e : {&pbc, &plain}) {
    e->engine.start();
    for (int track = 2; track < 5; track++) {
      CHECK_EQ(e->host.lastTrack(), track);
      e->engine.onRemoteButton(RemoteButton::Pause);
      e->engine.onEof();
      CHECK_EQ(e->host.lastTrack(), track);
      CHECK(!e->host.has(TimerId::Navigation));
      // Back in it, and to its end again.
      e->engine.onPlayingAgain();
      e->engine.onEof();
      CHECK_EQ(e->host.lastTrack(), track);
      e->engine.onRemoteButton(RemoteButton::Play);
      e->host.fire(TimerId::Navigation);
    }
    CHECK_EQ(e->host.lastTrack(), 5);
  }
}

TEST(pause_holds_a_clip_that_repeats) {
  for (const int loop : {0, 2}) {
    PsdBuilder b;
    b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(1)}, .loop = loop});
    b.playlist(1, {.items = {3}});
    Engine e(b);
    e.engine.start();
    e.engine.onRemoteButton(RemoteButton::Pause);
    e.engine.onEof();
    CHECK_EQ(e.host.loadedTracks.size(), size_t{1});
    e.engine.onRemoteButton(RemoteButton::Play);
    e.host.fire(TimerId::Navigation);
    CHECK((e.host.loadedTracks == std::vector<int>{2, 2}));
  }
}

TEST(what_an_item_left_to_do_is_dropped_with_it) {
  // No menus. Track 2 is over under Pause, with track 3 to follow; or the
  // user went back in it, and that's to follow its next end.
  for (const bool wentBack : {false, true}) {
    Engine e(PsdBuilder{}, {});
    e.engine.start();
    e.engine.onRemoteButton(RemoteButton::Pause);
    e.engine.onEof();
    if (wentBack) e.engine.onPlayingAgain();
    e.engine.onRemoteButton(RemoteButton::Next);
    CHECK_EQ(e.host.lastTrack(), 3);
    e.engine.onRemoteButton(RemoteButton::Pause);
    e.engine.onRemoteButton(RemoteButton::Play);
    CHECK(!e.host.has(TimerId::Navigation));
    CHECK((e.host.loadedTracks == std::vector<int>{2, 3}));
    e.engine.onEof();
    CHECK_EQ(e.host.lastTrack(), 4);
  }
}

TEST(going_somewhere_under_pause_ends_it) {
  // A paused video, then Next to a list that starts with a pause of its own,
  // or Return to a menu with nothing to show: their waits must run.
  PsdBuilder b;
  b.playlist(0, {.items = {2}, .next = PsdBuilder::slot(1), .ret = PsdBuilder::slot(2)});
  b.playlist(1, {.items = {0, 3}, .wait = 3});
  b.selection(2, {.item = 99, .choices = {PsdBuilder::slot(0)}, .totime = 20, .timeout = PsdBuilder::slot(0)});
  for (const RemoteButton key : {RemoteButton::Next, RemoteButton::Return}) {
    Engine e(b);
    e.engine.start();
    e.engine.onRemoteButton(RemoteButton::Pause);
    e.engine.onRemoteButton(key);
    CHECK(e.engine.isWaiting());
    e.host.fire(TimerId::Navigation);
    CHECK_EQ(e.host.lastTrack(), key == RemoteButton::Next ? 3 : 2);
  }
  // Getting there because the item ended is another matter: that takes Play.
  b.playlist(3, {.items = {2}, .next = PsdBuilder::slot(2)});
  Engine paused(b, PsdBuilder::lot(PsdBuilder::slot(3)));
  paused.engine.start();
  paused.engine.onRemoteButton(RemoteButton::Pause);
  paused.engine.onEof();
  CHECK(paused.engine.state().kind == Kind::Playing);
  CHECK(!paused.engine.isWaiting());
  paused.engine.onRemoteButton(RemoteButton::Play);
  paused.host.fire(TimerId::Navigation);
  CHECK(paused.engine.state().kind == Kind::Menu);
  CHECK(paused.engine.isWaiting());
}

TEST(going_back_in_an_item_puts_off_what_follows_it) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3}, .wait = 5, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 4, .choices = {PsdBuilder::slot(0)}, .totime = 20, .timeout = PsdBuilder::slot(2)});
  b.playlist(2, {.items = {5}});
  Engine e(b);
  e.engine.start();
  e.engine.onPlayingAgain();  // nothing was over: no effect
  e.engine.onEof();
  CHECK(e.engine.isWaiting());
  int plays = e.host.plays;
  e.engine.onPlayingAgain();  // the user seeks back a minute
  CHECK(!e.engine.isWaiting());
  CHECK(!e.host.has(TimerId::Navigation));
  CHECK_EQ(e.host.plays, plays + 1);  // the disc was going on: it plays from there
  e.engine.onEof();
  CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{5000});
  // Paused while it waits, then the user goes back in it: still paused.
  e.engine.onRemoteButton(RemoteButton::Pause);
  plays = e.host.plays;
  e.engine.onPlayingAgain();
  CHECK_EQ(e.host.plays, plays);
  e.engine.onRemoteButton(RemoteButton::Play);
  CHECK_EQ(e.host.plays, plays + 1);
  CHECK(!e.engine.isWaiting());  // not before it ends
  e.engine.onEof();
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onEof();
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.lastTrack(), 4);

  // The same in a menu.
  e.engine.onEof();
  CHECK(e.engine.isWaiting());
  e.engine.onPlayingAgain();
  CHECK(!e.engine.isWaiting());
  e.engine.onEof();
  CHECK(e.engine.isWaiting());
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.lastTrack(), 5);

  // Played again, it doesn't stay behind a menu that shows nothing.
  b.selection(1, {.item = 99, .choices = {PsdBuilder::slot(0)}});
  Engine again(b);
  again.engine.start();
  again.engine.onEof();
  again.engine.onPlayingAgain();
  again.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(again.host.stops, 1);
}

TEST(going_back_in_what_a_menu_is_shown_over) {
  // The menu has no item: it's chosen from over the last picture of the
  // video before, which can still be gone back in.
  PsdBuilder b;
  b.playlist(0, {.items = {2}, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 0, .choices = {PsdBuilder::slot(0)}, .totime = 20, .timeout = PsdBuilder::slot(2)});
  b.selection(2, {.item = 0, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  CHECK(e.engine.hasItem());
  e.engine.onEof();
  CHECK(e.engine.state().kind == Kind::Menu);
  CHECK(!e.engine.hasItem());
  CHECK(e.engine.isWaiting());
  const int plays = e.host.plays;
  e.engine.onPlayingAgain();
  CHECK_EQ(e.host.plays, plays + 1);
  CHECK(!e.engine.isWaiting());  // the menu doesn't time out in the middle of it
  e.engine.onEof();
  CHECK_EQ(e.host.timers[TimerId::Navigation].ms, int64_t{20000});
  e.engine.onPlayingAgain();
  CHECK_EQ(e.host.stops, 0);
  // Still playing when the next menu with nothing to show comes: it stops.
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.loadedTracks.size(), size_t{2});
  e.engine.onEof();
  e.host.fire(TimerId::Navigation);
  CHECK_EQ(e.host.stops, 0);
  CHECK(!e.engine.isWaiting());
  e.engine.onPlayingAgain();  // over the second menu, which doesn't time out
  e.engine.onEof();
  CHECK(!e.engine.isWaiting());
  CHECK(e.engine.state().kind == Kind::Menu);
}

TEST(idle_menu_with_nothing_to_show_does_not_end_the_disc) {
  // Its picture and the list it times out to are both missing: lap after
  // lap nothing loads, but time does pass.
  PsdBuilder b;
  b.selection(0, {.item = 98, .choices = {PsdBuilder::slot(0)}, .totime = 30, .timeout = PsdBuilder::slot(1)});
  b.playlist(1, {.items = {99}, .wait = 2, .next = PsdBuilder::slot(0)});
  Engine e(b);
  e.engine.start();
  for (int lap = 0; lap < 300; lap++) e.host.fire(TimerId::Navigation);
  CHECK(e.engine.state().kind == Kind::Menu);
}

namespace {

// Menu with 12 choices numbered from bsn 0: choice k plays track 10 + k.
PsdBuilder twelveChoiceMenu() {
  PsdBuilder b;
  PsdBuilder::Selection menu{.item = 2, .bsn = 0};
  for (int k = 0; k < 12; k++) {
    menu.choices.push_back(PsdBuilder::slot(k + 1));
    b.playlist(k + 1, {.items = {10 + k}});
  }
  b.selection(0, menu);
  return b;
}

}  // namespace

TEST(offsets_in_another_unit) {
  // Always 8 bytes, says the standard, but INFO.VCD says how many: for
  // LOT.VCD and for what the descriptors say of each other alike. With 4,
  // slot k is at k * 16.
  const auto slot = [](int k) { return static_cast<uint16_t>(k * 16); };
  PsdBuilder b;
  b.selection(0, {.item = 2, .choices = {slot(2)}, .totime = 0, .timeout = slot(1)});
  b.playlist(1, {.items = {3}, .next = slot(2)});
  b.playlist(2, {.items = {4}});
  FakeHost host;
  vcd::VcdInfo info;
  info.offsetMultiplier = 4;
  PbcEngine engine(info, entries(), PsdBuilder::lot(slot(0)), b.psd, tracks(), {}, &host, &host);
  engine.start();
  engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(host.lastTrack(), 4);
  engine.start();
  engine.onEof();
  CHECK_EQ(host.lastTrack(), 3);
  engine.onEof();
  CHECK_EQ(host.lastTrack(), 4);
}

TEST(two_digit_menu_numbers) {
  Engine e(twelveChoiceMenu());
  e.engine.start();
  CHECK_EQ(e.engine.state().firstChoice, 0);
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.lastTrack(), 2);  // still waiting: 1x could be 10 or 11
  CHECK(e.host.has(TimerId::DigitEntry));
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.lastTrack(), 21);  // choice 11
}

TEST(digit_that_cannot_grow_selects_at_once) {
  Engine e(twelveChoiceMenu());
  e.engine.start();
  e.engine.onRemoteButton(RemoteButton::Number, 5);
  CHECK_EQ(e.host.lastTrack(), 15);
}

TEST(single_digit_selected_after_pause) {
  Engine e(twelveChoiceMenu());
  e.engine.start();
  e.engine.onRemoteButton(RemoteButton::Number, 0);  // bsn 0: choice 0 exists
  e.host.fire(TimerId::DigitEntry);
  CHECK_EQ(e.host.lastTrack(), 10);
}

TEST(menu_times_out_after_the_number_being_typed) {
  // The time runs out, or its clip ends with no wait after it, just after a
  // "1": a choice by itself, or only the start of one.
  for (const int totime : {0, 5}) {
    for (const int bsn : {1, 5}) {
      PsdBuilder b;
      PsdBuilder::Selection menu{.item = 2, .bsn = bsn, .totime = totime, .timeout = PsdBuilder::slot(2)};
      menu.choices.assign(12, PsdBuilder::slot(1));
      b.selection(0, menu);
      b.playlist(1, {.items = {3}});
      b.playlist(2, {.items = {4}});
      Engine e(b);
      e.engine.start();
      if (totime != 0) e.engine.onEof();
      e.engine.onRemoteButton(RemoteButton::Number, 1);
      if (totime == 0) e.engine.onEof();
      e.host.fire(TimerId::Navigation);
      CHECK_EQ(e.host.lastTrack(), 2);
      e.host.fire(TimerId::DigitEntry);
      if (bsn == 1) {
        CHECK_EQ(e.host.lastTrack(), 3);
        CHECK(!e.host.has(TimerId::Navigation));
      } else {
        CHECK_EQ(e.host.lastTrack(), 2);
        e.host.fire(TimerId::Navigation);
        CHECK_EQ(e.host.lastTrack(), 4);
      }
    }
  }
}

TEST(stop_then_play_restarts_disc) {
  PsdBuilder b;
  b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(1)}});
  b.playlist(1, {.items = {3}});
  Engine e(b);
  e.engine.start();
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onRemoteButton(RemoteButton::Stop);
  CHECK_EQ(e.host.stops, 1);
  CHECK(e.engine.state().kind == Kind::Stopped);
  e.engine.onRemoteButton(RemoteButton::Play);
  CHECK_EQ(e.host.lastTrack(), 2);
  CHECK(e.engine.state().kind == Kind::Menu);
}

TEST(reaching_the_end_list_stops_what_is_playing) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3}, .next = PsdBuilder::slot(1)});
  b.end(1);
  Engine e(b);
  e.engine.start();
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onRemoteButton(RemoteButton::Next);  // to the End list, mid-video
  CHECK(e.engine.state().kind == Kind::End);
  CHECK_EQ(e.host.stops, 1);
  e.engine.onRemoteButton(RemoteButton::Play);  // restarts the disc
  CHECK_EQ(e.host.lastTrack(), 2);
  CHECK(e.engine.state().kind == Kind::Playing);
}

TEST(videos_go_on_where_the_menus_break_off) {
  // An offset far past the end of the PSD, and one into nonsense.
  for (const uint16_t broken : {uint16_t{0x7000}, PsdBuilder::slot(3)}) {
    PsdBuilder b;
    b.playlist(0, {.items = {5}, .next = broken});
    b.selection(1, {.item = 39, .totime = 0, .timeout = broken});
    b.playlist(2, {.items = {1000}, .next = broken});
    b.end(3);
    b.psd[3 * 64] = 0x77;
    {
      // From the start: all of them.
      Engine e(b, PsdBuilder::lot(broken));
      e.engine.start();
      CHECK_EQ(e.host.lastTrack(), 2);
      CHECK(e.engine.state().kind == Kind::Playing);
      e.engine.onEof();
      CHECK_EQ(e.host.lastTrack(), 3);
    }
    {
      // After the intro: those that follow it. Return tries the menus again.
      Engine e(b);
      e.engine.start();
      e.engine.onEof();
      CHECK((e.host.loadedTracks == std::vector<int>{5, 6}));
      CHECK_EQ(e.engine.resumePoint().value_or(PbcEngine::ResumePoint{}).plainTrack, 6);
      e.engine.onRemoteButton(RemoteButton::Return);
      CHECK_EQ(e.host.lastTrack(), 5);
    }
    {
      // The last but one: then it's over, once the last has played.
      Engine e(b, PsdBuilder::lot(PsdBuilder::slot(1)));
      for (int i = 0; i < 2; i++) {
        e.engine.start();
        CHECK_EQ(e.host.lastTrack(), 39);
        e.engine.onEof();
        CHECK_EQ(e.host.lastTrack(), 40);
        e.engine.onEof();
        CHECK(e.engine.state().kind == Kind::End);
      }
    }
    {
      // Nothing that has played was a video.
      Engine e(b, PsdBuilder::lot(PsdBuilder::slot(2)));
      e.engine.start();
      CHECK_EQ(e.host.lastTrack(), 2);
    }
  }
}

TEST(next_past_a_damaged_list) {
  constexpr uint16_t kBroken = 0x7000;
  // To where the current node leads by itself, or else to the next video.
  for (const int item : {5, 40}) {
    // A menu. And what isn't something else: the same node again, a damaged
    // one, the end, a list that has nothing to show, and one that begins with
    // the same video.
    for (const int target : {1, 0, 9, 2, 3, 4}) {
      PsdBuilder b;
      b.selection(0, {.item = item, .totime = 5, .timeout = PsdBuilder::slot(target), .next = kBroken});
      b.selection(1, {.item = 30, .choices = {PsdBuilder::slot(0)}});
      b.end(2);
      b.playlist(3, {.items = {99, 0}, .wait = 255});  // 99 isn't on the disc
      b.playlist(4, {.items = {99, item, 7}});
      // While it plays, while the disc waits, under Pause, and after going
      // back in it.
      for (const int how : {0, 1, 2, 3}) {
        Engine e(b);
        e.engine.start();
        if (how > 0) e.engine.onEof();
        if (how == 2) e.engine.onRemoteButton(RemoteButton::Pause);
        if (how == 3) e.engine.onPlayingAgain();
        e.engine.onRemoteButton(RemoteButton::Next);
        CHECK_EQ(e.host.stops, 0);
        CHECK(e.engine.state().kind == (target == 1 ? Kind::Menu : Kind::Playing));
        if (target == 1) {
          CHECK_EQ(e.host.lastTrack(), 30);
        } else if (item == 5) {
          CHECK_EQ(e.host.lastTrack(), 6);
        } else {
          CHECK_EQ(e.host.loadedTracks.size(), size_t{1});  // the last video goes on
        }
      }
    }
  }
  // To the current list's next item that is something else, or else to the
  // next video.
  for (const int item : {5, 40}) {
    for (const bool another : {false, true}) {
      PsdBuilder b;
      if (another) b.playlist(0, {.items = {item, 99, item, 0, 3}, .wait = 5, .next = kBroken});
      if (!another) b.playlist(0, {.items = {item, 99, item, 0}, .wait = 255, .next = kBroken});
      for (const bool over : {false, true}) {
        Engine e(b);
        e.engine.start();
        if (over) {
          e.engine.onEof();
          if (e.host.loadedTracks.size() > 1) e.engine.onEof();  // no wait between its two times
        }
        const bool ends = !another && item == 40 && over;  // there's nothing more
        const size_t before = e.host.loadedTracks.size();
        e.engine.onRemoteButton(RemoteButton::Next);
        CHECK(e.engine.state().kind == (ends ? Kind::End : Kind::Playing));
        if (ends || (!another && item == 40)) {
          CHECK_EQ(e.host.loadedTracks.size(), before);
        } else {
          CHECK_EQ(e.host.stops, 0);
          CHECK_EQ(e.host.lastTrack(), another ? 3 : 6);
        }
      }
    }
  }
}

TEST(next_forgets_what_played_before_a_restart) {
  // A pause, then a video; and Next during the pause.
  PsdBuilder b;
  b.playlist(0, {.items = {0, 10}, .wait = 5, .next = 0x7000});
  Engine e(b);
  for (int i = 0; i < 2; i++) {
    e.engine.start();
    CHECK(e.engine.isWaiting());
    e.engine.onRemoteButton(RemoteButton::Next);
    CHECK_EQ(e.host.lastTrack(), 10);
    e.engine.onRemoteButton(RemoteButton::Stop);
  }
}

TEST(what_is_left_on_screen_can_be_put_back_there) {
  // Return, from the end of a chapter under Pause, to a disc that starts with
  // a pause of its own: the chapter's last picture stays.
  PsdBuilder b;
  b.playlist(0, {.items = {0, 10}, .wait = 5});
  Engine e(b);
  e.engine.jumpToEntry(2);
  e.engine.onRemoteButton(RemoteButton::Pause);
  e.engine.onEof();
  e.engine.onRemoteButton(RemoteButton::Return);
  CHECK_EQ(e.host.stops, 0);
  const auto point = e.engine.resumePoint();
  CHECK_EQ(point.value_or(PbcEngine::ResumePoint{}).plainTrack, 3);
  CHECK(e.engine.resume(*point, 1));
}

TEST(next_doesn_t_play_again_what_repeats) {
  // Under Pause, the clip is to play again, or the list only stays there.
  constexpr uint16_t kBroken = 0x7000;
  PsdBuilder b;
  b.selection(0, {.item = 5, .totime = 255, .loop = 2, .next = kBroken});
  b.playlist(1, {.items = {5}, .wait = 255, .next = kBroken});
  for (const int slot : {0, 1}) {
    Engine e(b, PsdBuilder::lot(PsdBuilder::slot(slot)));
    e.engine.start();
    e.engine.onRemoteButton(RemoteButton::Pause);
    e.engine.onEof();
    e.engine.onRemoteButton(RemoteButton::Next);
    CHECK((e.host.loadedTracks == std::vector<int>{5, 6}));
  }
}

TEST(next_lets_the_last_video_play_after_going_back_in_it) {
  PsdBuilder b;
  b.playlist(0, {.items = {40}, .wait = 5, .next = 0x7000});
  Engine e(b);
  e.engine.start();
  e.engine.onEof();
  e.engine.onPlayingAgain();
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.stops, 0);
  CHECK(e.engine.state().kind == Kind::Playing);
}

TEST(next_from_a_damaged_list_that_shows_nothing) {
  PsdBuilder b;
  b.playlist(0, {.items = {40}, .next = PsdBuilder::slot(1)});
  b.playlist(1, {.items = {99}, .wait = 255, .next = 0x7000});  // 99 isn't on the disc
  Engine e(b);
  e.engine.start();
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.stops, 1);
  CHECK(e.engine.state().kind == Kind::Playing);  // it waits, for ever
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK(e.engine.state().kind == Kind::End);
}

TEST(next_gets_past_damaged_menus) {
  constexpr uint16_t kBroken = 0x7000;
  // While it plays, and once it's over and only waits for a key.
  for (const bool over : {false, true}) {
    for (const bool selection : {false, true}) {
      for (const int item : {5, 40}) {
        PsdBuilder b;
        if (selection) {
          b.selection(0, {.item = item, .totime = 255, .next = kBroken});
        } else {
          b.playlist(0, {.items = {item}, .wait = 255, .next = kBroken});
        }
        Engine e(b);
        e.engine.start();
        if (over) e.engine.onEof();
        CHECK(e.engine.state().kind == Kind::Playing);
        e.engine.onRemoteButton(RemoteButton::Next);
        if (item == 5) {
          CHECK_EQ(e.host.lastTrack(), 6);
        } else {
          CHECK_EQ(e.host.lastTrack(), 40);  // there's none after it
          CHECK(e.engine.state().kind == (over ? Kind::End : Kind::Playing));
        }
      }
    }
  }
}

TEST(what_is_chosen_has_to_be_there) {
  PsdBuilder b;
  constexpr uint16_t kBroken = 0x7000;
  b.selection(0,
              {.item = 5, .choices = {kBroken, PsdBuilder::slot(1)}, .next = kBroken, .prev = kBroken, .ret = kBroken});
  b.playlist(1, {.items = {6}});
  Engine e(b);
  e.engine.start();
  for (const RemoteButton btn : {RemoteButton::Next, RemoteButton::Prev, RemoteButton::Return}) {
    e.engine.onRemoteButton(btn);
  }
  e.engine.onRemoteButton(RemoteButton::Number, 1);
  CHECK_EQ(e.host.loadedTracks.size(), size_t{1});
  CHECK_EQ(e.host.stops, 0);
  CHECK(e.engine.state().kind == Kind::Menu);
  e.engine.onRemoteButton(RemoteButton::Number, 2);
  CHECK_EQ(e.host.lastTrack(), 6);
}

TEST(zero_wait_cycle_without_playable_items_ends_the_disc) {
  // Corrupt PSD: a selection with nothing to play and totime 0 that times
  // out to itself, and a playlist of unresolvable items with wait 0 whose
  // next is itself. Both used to recurse until the stack overflowed.
  PsdBuilder b;
  b.selection(0, {.item = 0, .totime = 0, .timeout = PsdBuilder::slot(0)});
  b.playlist(1, {.items = {99}, .wait = 0, .next = PsdBuilder::slot(1)});
  Engine sel(b);
  sel.engine.start();
  CHECK(sel.engine.state().kind == Kind::End);

  Engine list(b, PsdBuilder::lot(PsdBuilder::slot(1)));
  list.engine.start();
  CHECK(list.engine.state().kind == Kind::End);
  // Play restarts it, and the cycle is detected again rather than the
  // count carrying over.
  list.engine.onRemoteButton(RemoteButton::Play);
  CHECK(list.engine.state().kind == Kind::End);
}

TEST(short_zero_wait_chain_is_followed) {
  // Two empty nodes chained with totime 0 before a real menu: fine.
  PsdBuilder b;
  b.selection(0, {.item = 0, .totime = 0, .timeout = PsdBuilder::slot(1)});
  b.selection(1, {.item = 0, .totime = 0, .timeout = PsdBuilder::slot(2)});
  b.selection(2, {.item = 5, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  CHECK_EQ(e.host.lastTrack(), 5);
  CHECK(e.engine.state().kind == Kind::Menu);
}

TEST(plain_disc_next_prev_step_through_tracks) {
  PlainEngine e;
  e.engine.start();
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onRemoteButton(RemoteButton::Prev);
  CHECK_EQ(e.host.lastTrack(), 2);
  e.engine.onRemoteButton(RemoteButton::Prev);  // first track: restart it
  CHECK_EQ(e.host.lastTrack(), 2);
  CHECK_EQ(e.host.loadedTracks.size(), size_t{4});
  e.engine.onRemoteButton(RemoteButton::Return);  // no PBC: nothing to return to
  CHECK_EQ(e.host.loadedTracks.size(), size_t{4});
}

TEST(plain_disc_prev_after_the_end_plays_again) {
  PlainEngine e;
  e.engine.start();
  for (int n = 2; n < 40; n++) e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 40);
  e.engine.onEof();
  CHECK(e.engine.state().kind == Kind::End);
  e.engine.onRemoteButton(RemoteButton::Prev);
  CHECK_EQ(e.host.lastTrack(), 39);
  CHECK(e.engine.state().kind == Kind::Playing);
  CHECK(e.engine.resumePoint().has_value());
}

TEST(plain_disc_passes_over_missing_tracks) {
  // A sheet can leave tracks out (multi_file_cue_missing_a_track_file_...).
  std::map<int, vcd::StreamRef> some;
  for (int n : {3, 4, 7}) some[n] = tracks().at(n);
  PlainEngine e(some);
  e.engine.start();
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onEof();
  e.engine.onEof();
  CHECK_EQ(e.host.lastTrack(), 7);
  e.engine.onRemoteButton(RemoteButton::Prev);
  CHECK_EQ(e.host.lastTrack(), 4);
  e.engine.onRemoteButton(RemoteButton::Next);
  CHECK_EQ(e.host.lastTrack(), 7);
  e.engine.onEof();
  CHECK(e.engine.state().kind == Kind::End);

  PlainEngine none(std::map<int, vcd::StreamRef>{});
  none.engine.start();
  CHECK(none.engine.state().kind == Kind::End);
}

TEST(jump_to_entry_leaves_pbc_and_return_goes_back_to_menu) {
  PsdBuilder b;
  b.selection(0, {.item = 2, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  CHECK(e.engine.state().kind == Kind::Menu);
  e.engine.jumpToEntry(1);  // whole track 2, started at the chapter's time
  CHECK_EQ(e.host.lastLba, 2000);
  CHECK_EQ(e.host.lastSectors, 10);
  CHECK_EQ(e.host.lastStart, 2.5);
  e.engine.jumpToEntry(2);  // time unknown: the stream starts at its sector
  CHECK_EQ(e.host.lastLba, 3004);
  CHECK_EQ(e.host.lastSectors, 6);
  CHECK_EQ(e.host.lastStart, 0.0);
  e.engine.jumpToEntry(1);
  CHECK(e.engine.state().kind == Kind::Playing);
  e.engine.onEof();  // carries on with the next track
  CHECK_EQ(e.host.lastTrack(), 3);
  e.engine.onRemoteButton(RemoteButton::Return);
  CHECK(e.engine.state().kind == Kind::Menu);
  e.engine.jumpToEntry(99);  // out of range: ignored
  CHECK(e.engine.state().kind == Kind::Menu);
}

TEST(resume_point_round_trip_in_a_playlist) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3, 4}, .next = PsdBuilder::slot(1)});
  b.selection(1, {.item = 5, .choices = {PsdBuilder::slot(0)}});
  Engine e(b);
  e.engine.start();
  e.engine.onEof();
  CHECK_EQ(e.host.lastTrack(), 3);
  const auto point = e.engine.resumePoint();
  CHECK(point.has_value());
  CHECK_EQ(point->psdOffset, 0);
  CHECK_EQ(point->playlistIndex, 1);

  // A fresh engine (disc reopened) picks up from there...
  Engine again(b);
  CHECK(again.engine.resume(*point, 42.5));
  CHECK_EQ(again.host.lastTrack(), 3);
  CHECK_EQ(again.host.lastStart, 42.5);
  CHECK(again.engine.state().kind == Kind::Playing);
  // ...and the play list carries on normally after it.
  again.engine.onEof();
  CHECK_EQ(again.host.lastTrack(), 4);
  again.engine.onEof();
  CHECK_EQ(again.host.lastTrack(), 5);
  CHECK(again.engine.state().kind == Kind::Menu);

  // No resume point in a menu.
  CHECK(!again.engine.resumePoint().has_value());
}

TEST(resume_plain_track_and_reject_bogus_points) {
  PlainEngine e;
  e.engine.start();
  e.engine.onEof();
  const auto point = e.engine.resumePoint();
  CHECK(point.has_value());
  CHECK_EQ(point->plainTrack, 3);

  PlainEngine again;
  CHECK(again.engine.resume(*point, 10));
  again.engine.onEof();
  CHECK_EQ(again.host.lastTrack(), 4);

  PlainEngine fresh;
  vcd::PbcEngine::ResumePoint bogus = *point;
  bogus.streamLba = 999999;  // not on this disc
  CHECK(!fresh.engine.resume(bogus, 10));
  bogus = *point;
  bogus.plainTrack = 0;  // claims a PBC node, but the disc has no PBC
  CHECK(!fresh.engine.resume(bogus, 10));
  CHECK(fresh.host.loadedTracks.empty());
}

TEST(jump_to_an_entry_of_an_empty_track_is_ignored) {
  FakeHost host;
  std::map<int, vcd::StreamRef> streams = tracks();
  streams[3].sectorCount = 0;
  PbcEngine engine(vcd::VcdInfo{}, entries(), {}, {}, streams, {}, &host, &host);
  engine.start();
  engine.jumpToEntry(2);  // at track 3
  CHECK((host.loadedTracks == std::vector<int>{2}));
  engine.jumpToEntry(1);
  CHECK((host.loadedTracks == std::vector<int>{2, 2}));
}

TEST(entry_item_past_its_track_is_unplayable) {
  // A play list whose first item is ENTRIES.VCD entry 1 (item id 100 + n),
  // pointing 50 sectors into a 10-sector track: skipped, not played as an
  // empty stream; the next item plays.
  vcd::EntriesFile bad;
  bad.entries = {{.track = 2, .isoLba = 2050}};
  PsdBuilder b;
  b.playlist(0, {.items = {100, 3}});
  FakeHost host;
  PbcEngine engine(vcd::VcdInfo{}, bad, PsdBuilder::lot(), b.psd, tracks(), {}, &host, &host);
  engine.start();
  CHECK_EQ(host.loadedTracks.size(), size_t{1});
  CHECK_EQ(host.lastTrack(), 3);
}

TEST(going_back_in_what_the_last_list_left_on_screen) {
  // The end comes in a list, or a node, that has nothing to show of its own.
  for (const bool selection : {false, true}) {
    PsdBuilder b;
    b.playlist(0, {.items = {2, 3}, .next = PsdBuilder::slot(1)});
    if (selection) {
      b.selection(1, {.item = 0, .totime = 0});
    } else {
      b.playlist(1, {.items = {99}});
    }
    Engine e(b);
    e.engine.start();
    e.engine.onEof();
    e.engine.onEof();
    CHECK(e.engine.state().kind == Kind::End);
    CHECK_EQ(e.host.stops, 0);
    CHECK(!e.engine.resumePoint().has_value());
    e.engine.onPlayingAgain();
    CHECK(e.engine.state().kind == Kind::Playing);
    // That's where it is, and it can be put back there.
    const auto point = e.engine.resumePoint();
    CHECK_EQ(point.value_or(PbcEngine::ResumePoint{}).playlistIndex, 1);
    CHECK_EQ(point->psdOffset, 0);
    Engine again(b);
    CHECK(again.engine.resume(*point, 10));
    CHECK_EQ(again.host.lastTrack(), 3);
    again.engine.onEof();
    CHECK(again.engine.state().kind == Kind::End);
    // And it ends there again.
    e.engine.onEof();
    CHECK(e.engine.state().kind == Kind::End);
    e.engine.onRemoteButton(RemoteButton::Play);
    CHECK_EQ(e.host.lastTrack(), 2);
  }
}

TEST(resume_point_in_the_last_item_after_going_back_in_it) {
  PsdBuilder b;
  b.playlist(0, {.items = {2, 3, 99}});  // 99 isn't on the disc
  Engine e(b);
  e.engine.start();
  e.engine.onEof();
  e.engine.onEof();
  CHECK(e.engine.state().kind == Kind::End);
  CHECK(!e.engine.resumePoint().has_value());
  e.engine.onPlayingAgain();
  const auto point = e.engine.resumePoint();
  CHECK_EQ(point.value_or(PbcEngine::ResumePoint{}).playlistIndex, 1);
  Engine again(b);
  CHECK(again.engine.resume(*point, 10));
  CHECK_EQ(again.host.lastTrack(), 3);
  again.engine.onEof();
  CHECK(again.engine.state().kind == Kind::End);
}

TEST(menu_with_every_choice_disabled) {
  // Nothing to choose: it's no menu, and doesn't stay for ever either.
  for (const std::vector<uint16_t>& choices : {std::vector<uint16_t>{}, {PsdBuilder::kNone, 0xfffe}}) {
    for (const int item : {2, 99}) {  // 99: not on the disc
      PsdBuilder b;
      b.selection(0, {.item = item, .choices = choices, .totime = 10, .loop = 0, .next = PsdBuilder::slot(1)});
      b.selection(1, {.item = 3, .choices = {PsdBuilder::kNone, PsdBuilder::slot(0)}});
      Engine e(b);
      e.engine.start();
      CHECK(!e.engine.canChoose());
      CHECK(e.engine.state().kind == Kind::Playing);
      if (item == 2) e.engine.onEof();
      e.host.fire(TimerId::Navigation);
      CHECK_EQ(e.host.lastTrack(), 3);
      CHECK(e.engine.canChoose());
      CHECK(e.engine.state().kind == Kind::Menu);
      CHECK_EQ(e.engine.state().choiceCount, 2);
    }
  }
}
