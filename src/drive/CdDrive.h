#pragma once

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

// The drives of this computer, each once.
std::vector<DriveInfo> listDrives();

// Reads the Video CD in `device`: its track list, then the same as
// loadDisc() does for an image. The returned disc reads its sectors from
// the drive (DiscImage::openDevice). Also takes anything else libcdio can
// open as a disc, such as a .cue (that's how the tests reach this code).
// Throws DiscError: NoDisc, DriveUnreadable, UnsupportedFormat (a DVD) or
// NotVideoCd (an audio CD), besides what loadDisc() throws. Takes seconds
// on a real drive (spin-up, seeks): don't call it on the UI thread.
LoadedDisc loadDiscFromDrive(const std::string& device);

}  // namespace vcd
