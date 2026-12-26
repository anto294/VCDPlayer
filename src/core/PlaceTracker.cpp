#include "PlaceTracker.h"

namespace vcd {

bool Place::isWorthKeeping() const {
  constexpr double kMinLength = 120;
  constexpr double kMargin = 30;
  if (cutShort && isVideo) return true;
  return length >= kMinLength && seconds >= kMargin && seconds <= length - kMargin;
}

void PlaceTracker::onLoading(const std::optional<PbcEngine::ResumePoint>& point, double seconds) {
  cutShort_.reset();
  current_.reset();
  if (!point) return;
  Place p;
  p.point = *point;
  p.seconds = seconds;
  // By its size, 75 sectors a second (or somewhat more): for a video that is
  // damaged at its end, or starts at a chapter, there's nothing better. Not
  // even mpv's word, which is how far it has read then.
  constexpr double kSectorsPerSecond = 75;
  p.length = static_cast<double>(point->streamSectors) / kSectorsPerSecond;
  for (const auto& [number, video] : videos_) {
    if (point->streamLba < video.lba || point->streamLba >= video.lba + video.sectorCount) continue;
    p.isVideo = true;
    if (point->streamLba == video.lba && video.seconds >= 0) p.length = video.seconds;
  }
  current_ = p;
}

void PlaceTracker::onOpened() {
  failed_.reset();
  if (current_) current_->opened = true;
}

void PlaceTracker::onPosition(double seconds) {
  if (current_) current_->seconds = seconds;
}

void PlaceTracker::onFailed() {
  if (!failed_) failed_ = current_;
}

void PlaceTracker::onState(PbcEngine::State::Kind state) {
  playing_ = state == PbcEngine::State::Kind::Playing;
  // A video that broke off has been seen, as far as it goes, once the disc
  // has nothing more to go on to.
  if (!playing_ && failed_ && failed_->opened) failed_.reset();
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
