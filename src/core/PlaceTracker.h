#pragma once

#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "PbcEngine.h"

namespace vcd {

// Where a disc is, so as to go on from there another time: in one of its
// items, with the lists around it.
struct Place {
  PbcEngine::ResumePoint point;
  double seconds = 0;         // how far into the item
  double length = 0;          // of the item
  bool lengthIsKnown = true;  // or else that's a guess from its size
  bool isVideo = false;       // rather than a picture or clip of the disc's menus
  bool opened = false;        // the item plays, or has
  bool over = false;          // it has, to its end
  bool cutShort = false;      // the disc was stopped there, but not by the user

  // Whether it's worth going back to. Who leaves a video in its first or last
  // moments, or a short one, has seen what there is to see. But if it wasn't
  // the user who left, any moment of a video will do.
  bool isWorthKeeping() const;
};

// Follows a disc as it plays, to tell where it is.
class PlaceTracker {
 public:
  PlaceTracker() = default;
  PlaceTracker(std::map<int, StreamRef> videos, std::vector<EntriesEntry> chapters)
      : videos_(std::move(videos)), chapters_(std::move(chapters)) {}

  // The disc is started, from its beginning or from a place.
  void onStart() { played_ = false; }
  // An item is about to be opened, to play from `seconds` into it. No point:
  // it belongs to a menu (see PbcEngine::resumePoint()).
  void onLoading(const std::optional<PbcEngine::ResumePoint>& point, double seconds);
  void onOpened();
  void onPosition(double seconds);
  // It has played to its end; and the user has gone back in it.
  void onOver();
  void onPlayingAgain();
  // It was stopped to make room for nothing.
  void onUnloaded() { current_.reset(); }
  // The item couldn't be opened, or not be read to its end.
  void onFailed();
  // Any change of the disc's state.
  void onState(PbcEngine::State::Kind state);
  // The user has done something: the disc goes on from what is on now, even
  // if that can't be read.
  void onUserActed();
  // The disc is about to be stopped, but not by the user.
  void onCutShort();

  // None in a menu, at the end of the disc, or once it's stopped; unless it
  // was cut short. While nothing can be read, one item after the other, it's
  // the first of them: the disc hasn't really got any further.
  std::optional<Place> place() const;

  // Whether anything could be opened since the start. Until then, a place
  // known from before still holds.
  bool hasPlayed() const { return played_; }

 private:
  double lengthOf(const PbcEngine::ResumePoint& point) const;  // -1 if there's no telling

  std::map<int, StreamRef> videos_;
  std::vector<EntriesEntry> chapters_;
  std::optional<Place> current_;   // in the item loaded last
  std::optional<Place> failed_;    // in the first that failed since one was opened
  bool othersFailed_ = false;      // and so did some after it
  std::optional<Place> cutShort_;  // where the disc was cut short, until something plays again
  bool playing_ = false;           // rather than in a menu, at its end, or stopped
  bool played_ = false;            // see hasPlayed()
};

}  // namespace vcd
