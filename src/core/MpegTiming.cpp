#include "MpegTiming.h"

#include <algorithm>
#include <exception>
#include <vector>

#include "Cdxa.h"
#include "DiscError.h"
#include "PbcEngine.h"

namespace vcd {

namespace {

constexpr double kScrHz = 90000.0;
// Stream sectors normally each start with a pack, but tracks end with
// empty sectors (a postgap of 150 or more), which the backward scan from
// the end has to get past. Beyond that, the time is just unknown.
constexpr int64_t kMaxSectorsScanned = 600;
constexpr int64_t kSectorsPerRead = 16;

constexpr int kMaxReadErrors = 3;

}  // namespace

std::optional<double> firstPackScr(const uint8_t* data, size_t size) {
  constexpr size_t kPackHeaderBytes = 4 + 6;  // start code + SCR (MPEG-2: + extension)
  for (size_t i = 0; i + kPackHeaderBytes <= size; i++) {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1 || data[i + 3] != 0xBA) continue;
    const uint8_t* b = data + i + 4;
    uint64_t scr = 0;
    if ((b[0] & 0xF0) == 0x20) {
      // MPEG-1: '0010' SCR[32..30] 1 SCR[29..15] 1 SCR[14..0] 1
      scr = (uint64_t{b[0]} >> 1 & 0x07) << 30 | uint64_t{b[1]} << 22 | (uint64_t{b[2]} >> 1) << 15 |
            uint64_t{b[3]} << 7 | uint64_t{b[4]} >> 1;
    } else if ((b[0] & 0xC0) == 0x40) {
      // MPEG-2: '01' SCR[32..30] 1 SCR[29..28] SCR[27..15] 1 SCR[14..0] ...
      scr = (uint64_t{b[0]} >> 3 & 0x07) << 30 | (uint64_t{b[0]} & 0x03) << 28 | uint64_t{b[1]} << 20 |
            (uint64_t{b[2]} >> 3) << 15 | (uint64_t{b[2]} & 0x03) << 13 | uint64_t{b[3]} << 5 | uint64_t{b[4]} >> 3;
    } else {
      continue;
    }
    return static_cast<double>(scr) / kScrHz;
  }
  return std::nullopt;
}

std::optional<std::vector<uint8_t>> ScrFinder::tryRead(int64_t from, int64_t to) {
  if (readErrors_ >= kMaxReadErrors) return std::nullopt;
  try {
    return reader_.readForm2Range(from, to - from + 1);
  } catch (const DiscError& e) {
    // An image that ends before its disc does takes no time to say so.
    if (e.code() == DiscError::Code::DriveUnreadable) readErrors_++;
    return std::nullopt;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::optional<double> ScrFinder::near(const StreamRef& stream, int64_t lba, bool backward) {
  const int64_t first = stream.lba;
  const int64_t last = stream.lba + stream.sectorCount - 1;
  if (lba < first || lba > last) return std::nullopt;
  // Blocks of sectors, each read in disc order even when scanning backward:
  // stepping back one sector at a time costs a drive a turn of the disc for
  // each, minutes in all for a disc of many tracks. Going forward, though,
  // the first sector has it, normally: no need to risk a scratch further on.
  for (int64_t scanned = 0; scanned < kMaxSectorsScanned;) {
    const int64_t size = backward || scanned > 0 ? kSectorsPerRead : 1;
    const int64_t from = backward ? std::max(first, lba - scanned - size + 1) : lba + scanned;
    const int64_t to = backward ? lba - scanned : std::min(last, from + size - 1);
    if (from > to) break;
    scanned += size;
    const auto block = tryRead(from, to);
    if (!block && from == to) return std::nullopt;
    for (int64_t n = 0; n <= to - from; n++) {
      const int64_t sector = backward ? to - from - n : n;
      // With an unreadable sector somewhere in the block (a scratch), the
      // ones that come before it in the scan still count.
      const auto alone = block ? std::nullopt : tryRead(from + sector, from + sector);
      if (!block && !alone) return std::nullopt;
      const uint8_t* payload = block ? block->data() + sector * kForm2DataSize : alone->data();
      if (const std::optional<double> scr = firstPackScr(payload, kForm2DataSize)) return scr;
    }
  }
  return std::nullopt;
}

}  // namespace vcd
