#include "PlaceTracker.h"

namespace vcd {

bool Place::isWorthKeeping() const {
  constexpr double kMinLength = 120;
  constexpr double kMargin = 30;
  if (over) return false;
  if (cutShort && isVideo) return true;
  return length >= kMinLength && seconds >= kMargin && (!lengthIsKnown || seconds <= length - kMargin);
}

void PlaceTracker::onLoading(const std::optional<PbcEngine::ResumePoint>& point, double seconds) {
  cutShort_.reset();
  current_.reset();
  if (!point) return;
  Place p;
  p.point = *point;
  p.seconds = seconds;
  // By its size, 75 sectors a second, more or less: for a video that is
  // damaged at its end, there's nothing better. Not even mpv's word, which is
  // how far it has read then.
  constexpr double kSectorsPerSecond = 75;
  p.length = static_cast<double>(point->streamSectors) / kSectorsPerSecond;
  p.lengthIsKnown = false;
  for (const auto& [number, video] : videos_) {
    if (point->streamLba < video.lba || point->streamLba >= video.lba + video.sectorCount) continue;
    p.isVideo = true;
    if (video.seconds < 0) continue;
    // All of it, or from a chapter on.
    p.length = video.seconds * static_cast<double>(point->streamSectors) / static_cast<double>(video.sectorCount);
    p.lengthIsKnown = true;
  }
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
  // nothing more to go on to. But not if there was more, only unreadable:
  // that's no end, the disc is as good as cut short there.
  if (!playing_ && failed_ && failed_->opened && !othersFailed_) failed_.reset();
  if (state == Kind::End && failed_ && othersFailed_ && failed_->isWorthKeeping()) onCutShort();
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
