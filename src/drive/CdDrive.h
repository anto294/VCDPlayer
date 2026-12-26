#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "DiscLoader.h"

namespace vcd {

// Video CDs played straight from a CD/DVD drive, through libcdio. Plain
// C++ like the core (no Qt), so the unit tests can use it too.

struct DriveInfo {
  std::string device;  // what loadDiscFromDrive() takes: /dev/sr0, D:, ...
  std::string model;   // vendor and model, empty if the drive won't say
};

// The drives of this computer, each once. It has to open them, which waits
// for whatever a drive is busy with: seconds, when that's a scratch. Don't
// call it on the UI thread.
std::vector<DriveInfo> listDrives();

// Reads the Video CD in `device`: its track list, then the same as
// loadDisc() does for an image. The returned disc reads its sectors from
// the drive (DiscImage::openDevice). Also takes a .cue, through libcdio's
// own BIN/CUE driver (that's how the tests reach this code).
// Throws DiscError: NoDisc, DriveNotReady, DriveUnreadable, WrongKindOfDisc
// or NotVideoCd (an audio CD, a DVD, ...), besides what loadDisc() throws.
// Takes seconds on a real drive (spin-up, seeks): don't call it on the UI
// thread either. Setting *cancelled from another thread makes it throw as
// soon as the command in progress returns.
LoadedDisc loadDiscFromDrive(const std::string& device,
                             const std::shared_ptr<const std::atomic<bool>>& cancelled = nullptr);

}  // namespace vcd
