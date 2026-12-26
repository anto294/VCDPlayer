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
  // Refusals further apart than this have nothing to do with each other.
  static constexpr std::chrono::seconds kLongAgo{5};
  // Between a try and the next.
  static constexpr std::chrono::milliseconds kPause{250};

  // Whether it's worth trying again after an error. Only after a refusal: at
  // a scratch, the drive has done its best already.
  bool has(DiscError::Code why, Clock::time_point now = Clock::now()) {
    if (last_ && now - *last_ > kLongAgo) reset();
    if (why != DiscError::Code::DriveNotReady && why != DiscError::Code::NoDisc) {
      reset();
      return false;
    }
    last_ = now;
    if (!since_) since_ = now;
    if (why != DiscError::Code::NoDisc) {
      noDiscSince_.reset();
    } else if (!noDiscSince_) {
      noDiscSince_ = now;
    }
    if (noDiscSince_ && now - *noDiscSince_ >= kNoDisc) return false;
    return now - *since_ < kGettingReady;
  }

  // To be called when a read succeeds.
  void reset() { *this = DrivePatience(); }

 private:
  std::optional<Clock::time_point> since_;        // the first refusal in a row
  std::optional<Clock::time_point> noDiscSince_;  // the first in a row that says there's no disc
  std::optional<Clock::time_point> last_;         // the last one
};

}  // namespace vcd
