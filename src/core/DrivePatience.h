#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

#include "DiscError.h"

namespace vcd {

// How long to go on asking a drive that refuses to read, rather than take it
// at its word. After the computer was suspended it has to get ready all over
// again, and at first may not even have noticed that there's a disc in it.
class DrivePatience {
 public:
  using Clock = std::chrono::steady_clock;

  static constexpr std::chrono::seconds kGettingReady{20};
  static constexpr std::chrono::seconds kNoDisc{2};
  static constexpr std::chrono::seconds kLongAgo{5};
  // Between a try and the next.
  static constexpr std::chrono::milliseconds kPause{250};

  // `readErrors`: how long to go on after those. Not at all, normally: at a
  // scratch, the drive has done its best already.
  explicit DrivePatience(std::chrono::seconds readErrors = std::chrono::seconds(0)) : readErrors_(readErrors) {}

  // To be called before a read, not when trying it again. What the drive
  // answered long ago has nothing to do with it.
  void begin(Clock::time_point now = Clock::now()) {
    if (lastError_ && now - *lastError_ > kLongAgo) reset();
  }

  // Whether it's worth trying again after an error.
  bool has(DiscError::Code why, Clock::time_point now = Clock::now()) {
    // What counts is the time spent being told so, not the scratches in
    // between, nor the night the computer may have slept through meanwhile.
    Clock::duration more{};
    if (lastError_) more = std::min<Clock::duration>(now - *lastError_, kLongAgo);
    lastError_ = now;
    const bool refusedBefore = lastAnswer_ == DiscError::Code::NoDisc || lastAnswer_ == DiscError::Code::DriveNotReady;
    sameAnswer_ = why == lastAnswer_ ? sameAnswer_ + more : Clock::duration::zero();
    lastAnswer_ = why;
    switch (why) {
      case DiscError::Code::DriveUnreadable:
        return sameAnswer_ < readErrors_;
      case DiscError::Code::NoDisc:
      case DiscError::Code::DriveNotReady:
        if (refusedBefore) refusing_ += more;  // or it was busy with a scratch until now
        return refusing_ < kGettingReady && (why != DiscError::Code::NoDisc || sameAnswer_ < kNoDisc);
      default:
        return false;
    }
  }

  // To be called when a read succeeds.
  void reset() { *this = DrivePatience(readErrors_); }

 private:
  std::chrono::seconds readErrors_;
  std::optional<Clock::time_point> lastError_;
  std::optional<DiscError::Code> lastAnswer_;
  Clock::duration sameAnswer_{};  // how long it has given that one and no other
  Clock::duration refusing_{};    // how long it has refused, all in all
};

}  // namespace vcd
