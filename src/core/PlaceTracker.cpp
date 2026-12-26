#include "PlaceTracker.h"

#include <algorithm>

namespace vcd {

bool Place::isWorthKeeping() const {
  constexpr double kMinLength = 120;
  constexpr double kMargin = 30;
  if (over) return false;
  if (cutShort && isVideo) return true;
  return length >= kMinLength && seconds >= kMargin && (!lengthIsKnown || seconds <= length - kMargin);
}

double PlaceTracker::lengthOf(const PbcEngine::ResumePoint& point) const {
  for (const auto& [number, video] : videos_) {
    if (video.seconds >= 0 && point.streamLba == video.lba) return video.seconds;
    for (const EntriesEntry& chapter : chapters_) {
      if (chapter.track != number || chapter.isoLba != point.streamLba) continue;
      if (video.seconds >= 0 && chapter.trackSeconds >= 0) return video.seconds - chapter.trackSeconds;
    }
  }
  return -1;
}

void PlaceTracker::onLoading(const std::optional<PbcEngine::ResumePoint>& point, double seconds) {
  cutShort_.reset();
  current_.reset();
  if (!point) return;
  Place p;
  p.point = *point;
  p.seconds = seconds;
  p.isVideo = std::any_of(videos_.begin(), videos_.end(), [&p](const auto& video) {
    const StreamRef& v = video.second;
    return p.point.streamLba >= v.lba && p.point.streamLba < v.lba + v.sectorCount;
  });
  p.length = lengthOf(p.point);
  p.lengthIsKnown = p.length >= 0;
  // By its size, 75 sectors a second, more or less: for a video that is
  // damaged at its end, there's nothing better. Not even mpv's word, which is
  // how far it has read then.
  constexpr double kSectorsPerSecond = 75;
  if (!p.lengthIsKnown) p.length = static_cast<double>(point->streamSectors) / kSectorsPerSecond;
  current_ = p;
}

void PlaceTracker::onOpened() {
  played_ = true;
  failed_.reset();
  if (current_) current_->opened = true;
}

void PlaceTracker::onPosition(double seconds) {
  if (current_) current_->seconds = seconds;
}

void PlaceTracker::onOver() {
  if (current_) current_->over = true;
}

void PlaceTracker::onPlayingAgain() {
  failed_.reset();  // it was this one that broke off
  if (current_) current_->over = false;
}

void PlaceTracker::onFailed() {
  othersFailed_ = failed_.has_value();
  if (!failed_) failed_ = current_;
}

void PlaceTracker::onState(PbcEngine::State::Kind state) {
  using Kind = PbcEngine::State::Kind;
  playing_ = state == Kind::Playing;
  if (playing_ || state == Kind::Menu) cutShort_.reset();
  // A video that broke off has been seen, as far as it goes, if the disc has
  // nothing more to go on to. But not if there was more, only unreadable, nor
  // if it couldn't even be opened: that's no end, the disc is as good as cut
  // short there.
  if (!playing_ && failed_ && failed_->opened && !othersFailed_) failed_.reset();
  const bool takenUpThere = failed_ && !failed_->opened && failed_->seconds > 0;
  if (state == Kind::End && failed_ && (takenUpThere || failed_->isWorthKeeping())) onCutShort();
}

void PlaceTracker::onUserActed() { failed_.reset(); }

void PlaceTracker::onCutShort() {
  cutShort_ = place();
  if (cutShort_) cutShort_->cutShort = true;
}

std::optional<Place> PlaceTracker::place() const {
  if (cutShort_) return cutShort_;
  if (failed_) return failed_;
  return playing_ ? current_ : std::nullopt;
}

}  // namespace vcd
