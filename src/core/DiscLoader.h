#pragma once

#include <map>
#include <string>

#include "Cue.h"
#include "PbcEngine.h"
#include "VcdMeta.h"

namespace vcd {

struct LoadedDisc {
  Disc disc;
  DiscImage image;  // where each ISO sector lives in the .bin file(s)
  std::string volumeId;
  std::vector<uint8_t> volumeDescriptor;  // PvdInfo::sector
  VcdInfo info;
  EntriesFile entriesFile;
  std::vector<uint8_t> lot;                 // empty if PBC disabled or LOT.VCD absent or unreadable
  std::vector<uint8_t> psd;                 // empty if PBC disabled or PSD.VCD absent or unreadable
  std::map<int, StreamRef> trackStreams;    // CD track number -> Form2 stream
  std::map<int, StreamRef> segmentStreams;  // segment item number -> Form2 stream
};

// Opens a VCD disc from its .cue: parses the ISO9660 filesystem and PBC
// metadata, resolves the ISO LBA of every video track
// (MPEGAV/AVSEQnn.DAT, or MUSICnn.DAT on VCD 1.0) and segment item
// (SEGMENT/ITEMnnnn.DAT), plus the image layout mapping those onto the
// .bin (see imageLayout()). Throws
// std::runtime_error on invalid input/not a VCD.
// cuePath is UTF-8 (see Utf8Path.h).
LoadedDisc loadDisc(const std::string& cuePath);

// The same from a disc's track list and where its sectors are, for a disc
// that has no .cue (one in a drive: see src/drive/CdDrive.h). Every
// sector `image` holds must be a raw 2352-byte one.
LoadedDisc loadDisc(Disc disc, DiscImage image);

// What has become of a disc since it was opened.
enum class DiscPresence {
  Same,     // it's there
  Another,  // there's another one in the drive
  Gone      // the drive has none, or the image is no longer there
};

// Looks for `disc`, in its drive or on the disk. Reads a single sector to
// tell, one that was read to open it. Throws DiscError when a drive can't
// read it just now, so there's no telling.
DiscPresence lookForDisc(const LoadedDisc& disc);

}  // namespace vcd
