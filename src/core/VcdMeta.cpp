#include "VcdMeta.h"

#include <set>
#include <stdexcept>

#include "Cue.h"
#include "DiscError.h"
#include "FieldText.h"

namespace vcd {

namespace {

// Every field below is read out of a file on the disc image, i.e. untrusted
// input: a truncated or corrupt INFO/ENTRIES/PSD.VCD must make the parse
// fail cleanly, never read past the end of the buffer. All accessors go
// through this check, so no parser below indexes `buf` directly.
void requireBytes(const std::vector<uint8_t>& buf, size_t off, size_t len, const char* what) {
  if (off > buf.size() || len > buf.size() - off) {
    throw DiscError(DiscError::Code::CorruptImage, std::string(what) + " is truncated or corrupt.");
  }
}

uint8_t bcd(uint8_t byte) { return static_cast<uint8_t>((byte >> 4) * 10 + (byte & 0x0f)); }

uint8_t readU8(const std::vector<uint8_t>& buf, size_t off, const char* what) {
  requireBytes(buf, off, 1, what);
  return buf[off];
}

uint16_t readU16BE(const std::vector<uint8_t>& buf, size_t off, const char* what) {
  requireBytes(buf, off, 2, what);
  return static_cast<uint16_t>((static_cast<uint16_t>(buf[off]) << 8) | buf[off + 1]);
}

uint32_t readU32BE(const std::vector<uint8_t>& buf, size_t off, const char* what) {
  requireBytes(buf, off, 4, what);
  return (static_cast<uint32_t>(buf[off]) << 24) | (static_cast<uint32_t>(buf[off + 1]) << 16) |
         (static_cast<uint32_t>(buf[off + 2]) << 8) | static_cast<uint32_t>(buf[off + 3]);
}

}  // namespace

int64_t absoluteMsfToIsoLba(int mm, int ss, int ff) { return msfToLba(mm, ss, ff) - kCdLeadinSectors; }

VcdInfo parseInfoVcd(const std::vector<uint8_t>& buf) {
  constexpr const char* kWhat = "VCD/INFO.VCD";
  // Fixed header: everything read below lives in the first 0x38 bytes.
  requireBytes(buf, 0, 0x38, kWhat);
  VcdInfo info;
  info.id = std::string(reinterpret_cast<const char*>(buf.data()), 8);
  info.versionMajor = buf[8];
  info.systemProfileTag = buf[9];
  info.album = fieldText(buf.data() + 0x0a, 16);
  info.totalCds = readU16BE(buf, 0x1a, kWhat);
  info.thisCd = readU16BE(buf, 0x1c, kWhat);
  info.statusFlags = buf[0x2b];
  info.psdSize = readU32BE(buf, 0x2c, kWhat);
  info.pbcEnabled = info.psdSize > 0;
  info.firstSegmentMsf[0] = bcd(buf[0x30]);
  info.firstSegmentMsf[1] = bcd(buf[0x31]);
  info.firstSegmentMsf[2] = bcd(buf[0x32]);
  info.firstSegmentIsoLba =
      absoluteMsfToIsoLba(info.firstSegmentMsf[0], info.firstSegmentMsf[1], info.firstSegmentMsf[2]);
  info.offsetMultiplier = buf[0x33] != 0 ? buf[0x33] : 8;
  info.listIdsCount = readU16BE(buf, 0x34, kWhat);
  info.itemFilesCount = readU16BE(buf, 0x36, kWhat);
  return info;
}

EntriesFile parseEntriesVcd(const std::vector<uint8_t>& buf) {
  constexpr const char* kWhat = "VCD/ENTRIES.VCD";
  requireBytes(buf, 0, 0x0c, kWhat);
  EntriesFile f;
  f.id = std::string(reinterpret_cast<const char*>(buf.data()), 8);
  f.version = buf[8];
  f.systemProfileTag = buf[9];
  f.count = readU16BE(buf, 0x0a, kWhat);
  // The count comes from the file itself: make sure all of the entries it
  // announces are actually there before reserving/reading any of them.
  requireBytes(buf, 0x0c, static_cast<size_t>(f.count) * 4, kWhat);
  f.entries.reserve(f.count);
  for (int i = 0; i < f.count; i++) {
    const size_t off = 0x0c + static_cast<size_t>(i) * 4;
    EntriesEntry e;
    e.track = bcd(buf[off]);
    e.mm = bcd(buf[off + 1]);
    e.ss = bcd(buf[off + 2]);
    e.ff = bcd(buf[off + 3]);
    e.isoLba = absoluteMsfToIsoLba(e.mm, e.ss, e.ff);
    f.entries.push_back(e);
  }
  return f;
}

std::optional<int64_t> lotPsdByteOffset(const std::vector<uint8_t>& lot, int listId, int offsetMultiplier) {
  if (listId < 1) return std::nullopt;
  const size_t pos = 2 + static_cast<size_t>(listId - 1) * 2;
  if (pos + 2 > lot.size()) return std::nullopt;
  const uint16_t raw = readU16BE(lot, pos, "VCD/LOT.VCD");
  if (raw == 0xffff) return std::nullopt;
  return static_cast<int64_t>(raw) * offsetMultiplier;
}

PsdOfs psdOfs(uint16_t raw, int offsetMultiplier) {
  if (raw == 0xffff) return PsdOfs{PsdOfs::Kind::Disabled, 0};
  if (raw == 0xfffe || raw == 0xfffd) return PsdOfs{PsdOfs::Kind::MultiDefault, 0};
  return PsdOfs{PsdOfs::Kind::Offset, static_cast<int64_t>(raw) * offsetMultiplier};
}

ItemRef decodeItemId(int itemId) {
  ItemRef ref;
  ref.raw = itemId;
  if (itemId <= 1) {
    ref.kind = ItemRef::Kind::None;
  } else if (itemId <= 99) {
    ref.kind = ItemRef::Kind::Track;
    ref.track = itemId;
  } else if (itemId <= 599) {
    ref.kind = ItemRef::Kind::Entry;
    ref.entryIndex = itemId - 100;
  } else if (itemId <= 2979) {
    ref.kind = ItemRef::Kind::Segment;
    ref.segmentNumber = itemId - 1000 + 1;
  } else {
    ref.kind = ItemRef::Kind::Unknown;
  }
  return ref;
}

PsdDescriptor readPsdDescriptor(const std::vector<uint8_t>& buf, int64_t byteOffset, int offsetMultiplier) {
  constexpr const char* kWhat = "VCD/PSD.VCD";
  // byteOffset comes from LOT.VCD or from another descriptor's prev/next/
  // return/choice field, so it's as untrusted as the bytes it points to.
  if (byteOffset < 0) throw DiscError(DiscError::Code::CorruptImage, "VCD/PSD.VCD: negative descriptor offset.");
  const size_t o = static_cast<size_t>(byteOffset);
  const auto ofsAt = [&](size_t at) { return psdOfs(readU16BE(buf, at, kWhat), offsetMultiplier); };
  const uint8_t type = readU8(buf, o, kWhat);
  PsdDescriptor d;
  d.byteOffset = byteOffset;

  if (type == 0x10) {  // PSD_TYPE_PLAYLIST
    const uint8_t noi = readU8(buf, o + 1, kWhat);
    d.type = PsdType::Playlist;
    d.listId = readU16BE(buf, o + 2, kWhat);
    d.prevOfs = ofsAt(o + 4);
    d.nextOfs = ofsAt(o + 6);
    d.returnOfs = ofsAt(o + 8);
    d.playTime = readU16BE(buf, o + 0x0a, kWhat);
    d.delayTime = readU8(buf, o + 0x0c, kWhat);
    d.autoPauseTime = readU8(buf, o + 0x0d, kWhat);
    d.items.reserve(noi);
    for (int i = 0; i < noi; i++) {
      const int itemId = readU16BE(buf, o + 0x0e + static_cast<size_t>(i) * 2, kWhat);
      d.items.push_back(PsdItem{itemId, decodeItemId(itemId)});
    }
    d.byteLength = 0x0e + static_cast<int64_t>(noi) * 2;
    return d;
  }

  if (type == 0x18 || type == 0x1a) {  // PSD_TYPE_SELECTION / PSD_TYPE_SELECTION_EXT
    const uint8_t nos = readU8(buf, o + 2, kWhat);
    d.type = PsdType::Selection;
    d.extended = type == 0x1a;
    d.flags = readU8(buf, o + 1, kWhat);
    d.bsn = readU8(buf, o + 3, kWhat);
    d.listId = readU16BE(buf, o + 4, kWhat);
    d.prevOfs = ofsAt(o + 6);
    d.nextOfs = ofsAt(o + 8);
    d.returnOfs = ofsAt(o + 0x0a);
    d.defaultOfs = ofsAt(o + 0x0c);
    d.timeoutOfs = ofsAt(o + 0x0e);
    d.totime = readU8(buf, o + 0x10, kWhat);
    d.loop = readU8(buf, o + 0x11, kWhat);
    const int itemId = readU16BE(buf, o + 0x12, kWhat);
    d.item = PsdItem{itemId, decodeItemId(itemId)};
    d.choices.reserve(nos);
    for (int i = 0; i < nos; i++) {
      d.choices.push_back(ofsAt(o + 0x14 + static_cast<size_t>(i) * 2));
    }
    d.byteLength = 0x14 + static_cast<int64_t>(nos) * 2 + (d.extended ? 16 + 4 * nos : 0);
    return d;
  }

  if (type == 0x1f) {  // PSD_TYPE_END
    d.type = PsdType::End;
    d.nextDisc = readU8(buf, o + 1, kWhat);
    const int itemId = readU16BE(buf, o + 2, kWhat);
    d.item = PsdItem{itemId, decodeItemId(itemId)};
    d.byteLength = 8;
    return d;
  }

  d.type = PsdType::Unknown;
  d.rawType = type;
  d.byteLength = 1;
  return d;
}

bool psdHasStart(const std::vector<uint8_t>& lot, const std::vector<uint8_t>& psd, int offsetMultiplier) {
  const std::optional<int64_t> offset = lotPsdByteOffset(lot, 1, offsetMultiplier);
  if (!offset) return false;
  try {
    const PsdType type = readPsdDescriptor(psd, *offset, offsetMultiplier).type;
    return type == PsdType::Playlist || type == PsdType::Selection;
  } catch (const DiscError&) {
    return false;
  }
}

bool psdWorksWithoutEntries(const std::vector<uint8_t>& lot, const std::vector<uint8_t>& psd, int offsetMultiplier,
                            std::set<int> tracks) {
  bool usesEntries = false;
  auto look = [&](const ItemRef& item) {
    if (item.kind == ItemRef::Kind::Entry) usesEntries = true;
    if (item.kind == ItemRef::Kind::Track) tracks.erase(item.track);
  };
  std::vector<int64_t> pending;
  std::set<int64_t> seen;
  auto visit = [&](int64_t offset) {
    if (seen.insert(offset).second) pending.push_back(offset);
  };
  const int listIds = static_cast<int>(lot.size() / 2);
  for (int id = 1; id < listIds; id++) {
    if (const std::optional<int64_t> offset = lotPsdByteOffset(lot, id, offsetMultiplier)) visit(*offset);
  }
  while (!pending.empty()) {
    const int64_t offset = pending.back();
    pending.pop_back();
    PsdDescriptor d;
    try {
      d = readPsdDescriptor(psd, offset, offsetMultiplier);
    } catch (const DiscError&) {
      continue;  // leads nowhere
    }
    look(d.item.ref);
    for (const PsdItem& item : d.items) look(item.ref);
    for (const PsdOfs& next : {d.prevOfs, d.nextOfs, d.returnOfs, d.defaultOfs, d.timeoutOfs}) {
      if (next.kind == PsdOfs::Kind::Offset) visit(next.byteOffset);
    }
    for (const PsdOfs& next : d.choices) {
      if (next.kind == PsdOfs::Kind::Offset) visit(next.byteOffset);
    }
  }
  return !usesEntries || tracks.empty();
}

std::optional<int64_t> totimeToMs(int totime) {
  if (totime >= 255) return std::nullopt;
  if (totime <= 60) return static_cast<int64_t>(totime) * 1000;
  return static_cast<int64_t>((totime - 60) * 10 + 60) * 1000;
}

}  // namespace vcd
