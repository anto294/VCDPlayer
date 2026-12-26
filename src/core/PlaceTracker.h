#pragma once

#include <map>
#include <optional>
#include <utility>

#include "PbcEngine.h"

namespace vcd {

// Where a disc is, so as to go on from there another time: in one of its
// items, with the lists around it.
struct Place {
  PbcEngine::ResumePoint point;
  double seconds = 0;     // how far into the item
  double length = 0;      // of the item, or a fair guess
  bool isVideo = false;   // rather than a picture or clip of the disc's menus
  bool opened = false;    // the item plays, or has
  bool cutShort = false;  // the disc was stopped there, but not by the user

  // Whether it's worth going back to. Who leaves a video in its first or last
  // moments, or a short one, has seen what there is to see. But if it wasn't
  // the user who left, any moment of a video will do.
  bool isWorthKeeping() const;
};

// Follows a disc as it plays, to tell where it is.
class PlaceTracker {
 public:
  PlaceTracker() = default;
  explicit PlaceTracker(std::map<int, StreamRef> videos) : videos_(std::move(videos)) {}

  // An item is about to be opened, to play from `seconds` into it. No point:
  // it belongs to a menu (see PbcEngine::resumePoint()).
  void onLoading(const std::optional<PbcEngine::ResumePoint>& point, double seconds);
  void onOpened();
  void onPosition(double seconds);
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

 private:
  std::map<int, StreamRef> videos_;
  std::optional<Place> current_;   // in the item loaded last
  std::optional<Place> failed_;    // in the first that failed since one was opened
  std::optional<Place> cutShort_;  // where the disc was cut short, until something plays again
  bool playing_ = false;           // rather than in a menu, at its end, or stopped
};

}  // namespace vcd
