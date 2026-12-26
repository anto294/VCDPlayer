#pragma once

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
  // What it answered longer ago than this has nothing to do with a new read.
  static constexpr std::chrono::seconds kLongAgo{5};
  // Between a try and the next.
  static constexpr std::chrono::milliseconds kPause{250};

  // To be called before a read, not when trying it again.
  void begin(Clock::time_point now = Clock::now()) {
    if (lastError_ && now - *lastError_ > kLongAgo) reset();
  }

  // Whether it's worth trying again after an error. Only after a refusal: at
  // a scratch, the drive has done its best already.
  bool has(DiscError::Code why, Clock::time_point now = Clock::now()) {
    lastError_ = now;
    if (why != DiscError::Code::NoDisc) {
      noDiscSince_.reset();
    } else if (!noDiscSince_) {
      noDiscSince_ = now;
    }
    if (why != DiscError::Code::DriveNotReady && why != DiscError::Code::NoDisc) return false;
    if (!refusingSince_) refusingSince_ = now;
    if (noDiscSince_ && now - *noDiscSince_ >= kNoDisc) return false;
    return now - *refusingSince_ < kGettingReady;
  }

  // To be called when a read succeeds.
  void reset() { *this = DrivePatience(); }

 private:
  std::optional<Clock::time_point> refusingSince_;  // the first refusal since it last read something
  std::optional<Clock::time_point> noDiscSince_;    // the first in a row that says there's no disc
  std::optional<Clock::time_point> lastError_;
};

}  // namespace vcd
