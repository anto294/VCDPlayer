#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "VcdMeta.h"

namespace vcd {

// Reference (ISO LBA, see imageLayout()) to a Form2 stream already resolved
// by DiscLoader: a video track (MPEGAV/AVSEQnn.DAT) or a segment item
// (SEGMENT/ITEMnnnn.DAT).
struct StreamRef {
  int64_t lba = 0;
  int64_t sectorCount = 0;
  // Playback length from the stream's MPEG timestamps (see MpegTiming.h),
  // -1 if unknown. Only set for video tracks.
  double seconds = -1;
};

// Abstracts mpv away from PbcEngine, so the PBC state machine stays
// testable without a real player and has no dependency on libmpv/Qt.
class IPlaybackSink {
 public:
  virtual ~IPlaybackSink() = default;
  // startSeconds > 0 starts that far into the stream (resuming).
  virtual void loadAndPlay(int64_t lba, int64_t sectorCount, double startSeconds) = 0;
  virtual void play() = 0;
  virtual void pause() = 0;
  virtual void stop() = 0;  // stop and unload the current item
  // Whether the current item is a still picture. False while that isn't
  // known yet.
  virtual bool showsStill() const = 0;
};

// Abstracts the engine's one-shot timers. Each TimerId is independent;
// scheduling one replaces whatever was pending on that same id.
enum class TimerId {
  Navigation,  // wait/timeout of the current play list or selection node
  DigitEntry,  // commits a partially typed menu number
};

class ITimerHost {
 public:
  virtual ~ITimerHost() = default;
  virtual void scheduleTimeout(TimerId id, int64_t ms, std::function<void()> cb) = 0;
  virtual void cancelTimeout(TimerId id) = 0;
};

// Input from the "remote control". Stop halts playback and leaves the disc
// in the Stopped state; Play from Stopped (or from End) restarts it from
// the beginning, like a hardware player.
enum class RemoteButton { Number, Next, Prev, Return, Play, Pause, Stop };

// PBC (Playback Control) state machine: interprets the PSD.VCD descriptors
// and drives playback through IPlaybackSink, exposing the current state
// (playing / menu with N choices / end) to the UI. Reproduces the
// behavior of a real VCD player: PlayList = automatic playback advancing
// at the end of the track; Selection = shows an item (still/track) and
// waits for numeric input or arrow/Return navigation, with an optional
// timeout toward a default destination.
class PbcEngine {
 public:
  struct State {
    enum class Kind { Loading, Playing, Menu, End, Stopped };
    Kind kind = Kind::Loading;
    int choiceCount = 0;
    int firstChoice = 1;  // number of the first choice (the node's bsn)
  };

  PbcEngine(VcdInfo info, EntriesFile entriesFile, std::vector<uint8_t> lot, std::vector<uint8_t> psd,
            std::map<int, StreamRef> trackStreams, std::map<int, StreamRef> segmentStreams, IPlaybackSink* sink,
            ITimerHost* timerHost);

  bool pbcAvailable() const;

  // Starts playback from ListID 1 (standard entry point) if the disc has
  // PBC, otherwise from its first video track.
  void start();

  void onRemoteButton(RemoteButton btn, int number = 0);

  // How an item came to its end.
  enum class ItemEnd {
    Played,     // to its end
    Still,      // it's a still picture, still showing
    Unplayable  // it couldn't be read
  };
  // Call when the item being played is over (not when it's stopped or
  // replaced).
  void onEof(ItemEnd how = ItemEnd::Played);
  // Call when an item that was over plays again: the user went back in it.
  void onPlayingAgain();
  // Whether the current node has an item of its own, be it over by now or
  // unplayable. A menu may have none, and be chosen from over what was on
  // screen before.
  bool hasItem() const { return hasItem_; }
  // Whether the current node is a menu with something to choose.
  bool canChoose() const;

  // Whether the disc is about to go on by itself, after a wait of its own:
  // between two pictures of a slide show, or before a menu times out. Pause
  // holds the wait, and Play starts it over.
  bool isWaiting() const { return wait_ && wait_->state == Wait::State::Running; }

  State state() const;

  // Leaves PBC navigation and plays from ENTRIES.VCD entry `entryIndex`
  // (a chapter), then on through the following tracks, like a hardware
  // player's direct track access. Ignored if the entry doesn't resolve.
  void jumpToEntry(int entryIndex);

  // What is playing, enough to put playback back there later: the stream
  // itself plus the PBC node (or plain track) around it, so navigation
  // carries on normally once it finishes. The time within the stream is
  // the caller's (mpv's) business.
  struct ResumePoint {
    int64_t streamLba = 0;
    int64_t streamSectors = 0;
    int plainTrack = 0;      // > 0: sequential playback of this track (no PBC node)
    int64_t psdOffset = -1;  // >= 0: the PBC node being played
    int playlistIndex = -1;  // its item, when that node is a play list
  };
  // nullopt unless an item is playing (not in a menu, stopped or ended).
  std::optional<ResumePoint> resumePoint() const;
  // Restores `p` and plays its stream from startSeconds. Returns false,
  // changing nothing, if `p` doesn't fit this disc (stale or bogus data).
  bool resume(const ResumePoint& p, double startSeconds);

  // Notified (synchronously, on the same thread that calls
  // start()/onRemoteButton()/onEof()) on every state change.
  std::function<void(const State&)> onStateChanged;
  // Likewise when isWaiting() may have changed.
  std::function<void()> onWaitingChanged;

 private:
  struct Wait {
    int64_t ms;
    std::function<void()> then;
    enum class State {
      Running,
      Held,      // by Pause, until Play
      AfterItem  // to start when what's playing (again) ends
    };
    State state = State::Running;
  };

  // The list at an offset of PSD.VCD; nothing if there's none, i.e. the file
  // is damaged there.
  std::optional<PsdDescriptor> listAt(int64_t byteOffset) const;
  void goTo(std::optional<int64_t> byteOffset);
  // The same because the user said so, which is as good as Play. Nothing
  // happens if there's no such list.
  void goToChosen(int64_t byteOffset);
  // Where the menus break off, the disc needn't: plays the videos after the
  // last one played, as on a disc without menus.
  void goOnWithoutMenus();
  // Next, where the list it leads to is damaged: on to the first thing that is
  // something else: in what the current one still has to play, or leads to by
  // itself, or else the next video. If there's none, that's the end of the
  // disc, unless it isn't there yet.
  void nextWithoutList();
  // Where an item is; nothing if it can't be played (none, unknown,
  // unresolved).
  std::optional<StreamRef> streamOf(const ItemRef& ref) const;
  // Whether it can be played, and isn't what was played last.
  bool isSomethingElse(const PsdItem& item) const;
  // Returns false if it can't be played.
  bool playItemRef(const ItemRef& ref);
  // Playlist node: play its next item, or once all are done go to nextOfs.
  void playNextPlaylistItem();
  // Playlist node: wait its delay, which follows every item, and go on.
  void waitAfterPlaylistItem();
  // Selection node: its item came to an end. Play it again, or start waiting.
  void selectionItemOver(ItemEnd how);
  // Selection node whose item finished playing: wait `totime`, and extraMs
  // before it, then jump.
  void startSelectionWait(int64_t extraMs = 0);
  // Leaves a selection node nobody has chosen from.
  void timeOut(int64_t byteOffset);
  // Does `then` after `ms`, unless something else happens first. Under Pause,
  // the wait only starts with Play.
  void startWait(int64_t ms, std::function<void()> then);
  // Goes on from an item that's over: at once, but not under Pause.
  void goOn(const std::function<void()>& then);
  // Stops the clock of the running wait: held, or put off.
  void suspendWait(Wait::State state);
  void cancelWait();
  void playPlainTrack(int trackNumber, bool goingBack = false);
  // The closest video track after (or before) `trackNumber`, if any.
  std::optional<int> neighborTrack(int trackNumber, bool next) const;
  void end();
  // The current list is over, and doesn't say where to go from there.
  void nothingFollows();
  // Selects the menu choice numbered pendingNumber_, if it exists.
  void commitTypedNumber();
  // Follows a zero-wait jump taken without playing anything, ending the
  // disc instead if such jumps keep chaining (a cycle in a corrupt PSD).
  void jumpImmediately(int64_t byteOffset);
  void notify();
  void load(const StreamRef& stream, double startSeconds = 0);
  // For a node with nothing of its own to show: a picture that's on screen,
  // or the last one of a video, stays there; a video that's still playing
  // doesn't.
  void leaveOnlyPicture();
  bool isKnownStream(int64_t lba, int64_t sectors) const;

  VcdInfo info_;
  EntriesFile entriesFile_;
  std::vector<uint8_t> lot_;
  std::vector<uint8_t> psd_;
  std::map<int, StreamRef> trackStreams_;
  std::map<int, StreamRef> segmentStreams_;
  IPlaybackSink* sink_;
  ITimerHost* timerHost_;

  std::optional<PsdDescriptor> currentDescriptor_;
  int64_t currentOffset_ = -1;  // PSD byte offset of currentDescriptor_
  bool hasItem_ = false;        // see hasItem()
  bool sinkInUse_ = false;      // the sink shows something: that item, or what a node before left
  ResumePoint playing_;         // which is this, and how it came to that
  bool itemOver_ = false;       // what the sink shows has come to its end
  std::optional<Wait> wait_;    // see isWaiting()
  std::optional<int> plainTrack_;
  bool goingBack_ = false;      // plainTrack_ comes from Previous
  int lastTrack_ = 0;           // the last one played since the start, with menus or without (0 = none)
  int selectionPlaysLeft_ = 1;  // kPlayForever, or how many counting the current one
  int playlistIndex_ = -1;      // item of the current playlist being played
  int pendingNumber_ = -1;      // menu number typed so far (-1 = none)
  bool ended_ = false;
  bool listOver_ = false;   // at the end of a list that nothing follows
  bool endsAgain_ = false;  // the user went back in its last item, whose end is that end again
  bool stopped_ = false;
  bool paused_ = false;     // by the user, until Play or the next item
  int immediateJumps_ = 0;  // zero-wait jumps since something last played
};

}  // namespace vcd
