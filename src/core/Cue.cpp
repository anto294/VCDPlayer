#include "Cue.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "DiscError.h"
#include "Utf8Path.h"

namespace vcd {

namespace fs = std::filesystem;

int64_t msfToLba(int mm, int ss, int ff) { return (static_cast<int64_t>(mm) * 60 + ss) * kFramesPerSecond + ff; }

namespace {

int64_t parseMsf(const std::string& str) {
  static const std::regex kMsfRe(R"(^\s*(\d{1,4}):(\d{1,2}):(\d{1,2})\s*$)");
  std::smatch m;
  if (!std::regex_match(str, m, kMsfRe)) {
    throw DiscError(DiscError::Code::CueInvalid, "Invalid MSF timecode: \"" + str + "\"");
  }
  return msfToLba(std::stoi(m[1]), std::stoi(m[2]), std::stoi(m[3]));
}

int sectorSizeFromMode(const std::string& mode) {
  // "MODE2/2352", "MODE1/2352", "AUDIO", ...
  static const std::regex kModeRe(R"(/(\d{1,9})$)");
  std::smatch m;
  if (std::regex_search(mode, m, kModeRe)) return std::stoi(m[1]);
  return 2352;
}

std::string lowerAscii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool isUtf8(const std::string& s) {
  for (size_t i = 0; i < s.size(); i++) {
    const auto lead = static_cast<unsigned char>(s[i]);
    if (lead < 0x80) continue;
    const size_t more = lead >= 0xC2 && lead <= 0xDF   ? 1
                        : lead >= 0xE0 && lead <= 0xEF ? 2
                        : lead >= 0xF0 && lead <= 0xF4 ? 3
                                                       : 0;
    if (more == 0 || i + more >= s.size()) return false;
    for (size_t k = 1; k <= more; k++) {
      const auto next = static_cast<unsigned char>(s[i + k]);
      if (next < 0x80 || next > 0xBF) return false;
    }
    i += more;
  }
  return true;
}

std::string windows1252ToUtf8(const std::string& s) {
  // 0x80-0x9F; from 0xA0 on, the code points are the byte values.
  static constexpr std::array<char16_t, 32> kUpper = {0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                                      0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D,   0x017D, 0x8F,
                                                      0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                                      0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178};
  std::string out;
  for (const char ch : s) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x80) {
      out += ch;
      continue;
    }
    const unsigned c = byte < 0xA0 ? kUpper[byte - 0x80U] : byte;
    if (c >= 0x800) {
      out += static_cast<char>(0xE0U | (c >> 12U));
      out += static_cast<char>(0x80U | ((c >> 6U) & 0x3FU));
    } else {
      out += static_cast<char>(0xC0U | (c >> 6U));
    }
    out += static_cast<char>(0x80U | (c & 0x3FU));
  }
  return out;
}

// The file called `name` (which may have folders in it) in `cueDir`, or else
// one called the same but for upper and lower case.
std::optional<std::string> findFile(const fs::path& cueDir, const std::string& name) {
  const fs::path direct = cueDir / pathFromUtf8(name);
  std::error_code ec;
  if (fs::exists(direct, ec)) return pathToUtf8(direct);
  const fs::path dir = direct.parent_path();
  const std::string wanted = lowerAscii(pathToUtf8(direct.filename()));
  for (const auto& entry : fs::directory_iterator(dir.empty() ? fs::path(".") : dir, ec)) {
    if (entry.is_regular_file(ec) && lowerAscii(pathToUtf8(entry.path().filename())) == wanted) {
      return pathToUtf8(entry.path());
    }
  }
  return std::nullopt;
}

// Where a FILE directive's image is. The name is looked for as written
// first. If there's no such file, it's typically a sheet made on Windows:
// "DISC.BIN" also opens disc.bin there; it may be in a folder ("bin\disc.bin"),
// or carry the ripping machine's absolute path ("C:\rips\disc.bin"), of which
// the bare file name counts, next to the .cue itself; and an accented name
// may be in the system's code page, Windows-1252 in Western Europe, rather
// than UTF-8. (Not converted up front: on Unix a file's name can be those
// same bytes.)
std::string resolveBinPath(const fs::path& cueDir, const std::string& fileName) {
  std::vector<std::string> names = {fileName};
  if (!isUtf8(fileName)) names.push_back(windows1252ToUtf8(fileName));
  for (const std::string& name : names) {
    if (const std::optional<std::string> found = findFile(cueDir, name)) return *found;
    std::string slashes = name;
    std::replace(slashes.begin(), slashes.end(), '\\', '/');
    if (const std::optional<std::string> found = findFile(cueDir, slashes)) return *found;
    const auto sep = name.find_last_of("/\\");
    if (sep == std::string::npos) continue;
    if (const std::optional<std::string> found = findFile(cueDir, name.substr(sep + 1))) return *found;
  }
  return pathToUtf8(cueDir / pathFromUtf8(names.back()));  // not found: let the open fail with the name as written
}

// The image of a sheet for just one that isn't there by that name: renamed,
// or named in another code page (a Chinese or Russian one, say). The .bin
// called like the .cue, or else the only one next to it, unless there's
// another sheet that it may belong to.
std::optional<std::string> findOnlyImage(const fs::path& cuePath) {
  const fs::path dir = cuePath.parent_path();
  const std::string stem = lowerAscii(pathToUtf8(cuePath.stem()));
  std::error_code ec;
  std::vector<fs::path> images;
  bool otherSheets = false;
  for (const auto& entry : fs::directory_iterator(dir.empty() ? fs::path(".") : dir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    const std::string extension = lowerAscii(pathToUtf8(entry.path().extension()));
    if (extension == ".cue" && !fs::equivalent(entry.path(), cuePath, ec)) otherSheets = true;
    if (extension != ".bin") continue;
    if (lowerAscii(pathToUtf8(entry.path().stem())) == stem) return pathToUtf8(entry.path());
    images.push_back(entry.path());
  }
  if (images.size() != 1 || otherSheets) return std::nullopt;
  return pathToUtf8(images.front());
}

std::string trim(const std::string& s) {
  const auto start = s.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) return "";
  const auto end = s.find_last_not_of(" \t\r\n");
  return s.substr(start, end - start + 1);
}

}  // namespace

Disc parseCue(const std::string& cuePath) {
  std::ifstream in(pathFromUtf8(cuePath), std::ios::binary);
  if (!in) throw DiscError(DiscError::Code::CueUnreadable, "Unable to open .cue file: " + cuePath);
  // A sheet is a page of text. Anything big is another file, the .bin more
  // likely than not: no need to read hundreds of MB to find that out.
  constexpr size_t kMaxSheetBytes = size_t{1024} * 1024;
  std::string text(kMaxSheetBytes + 1, '\0');
  in.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<size_t>(in.gcount()));
  if (text.size() > kMaxSheetBytes) {
    throw DiscError(DiscError::Code::CueInvalid, "Too big to be a .cue file: " + cuePath);
  }
  // Windows tools (Notepad, some rippers) save .cue files with a UTF-8 byte
  // order mark; left in, it sits in front of the first "FILE" keyword and
  // the whole sheet parses as if it had no FILE directive at all.
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);

  // The file name is quoted when it has spaces, and may be left bare when
  // it hasn't (FILE DISC.BIN BINARY): group 1 or group 2 holds it.
  static const std::regex kFileRe(R"re(^FILE\s+(?:"([^"]+)"|(\S+))\s+(\S+))re", std::regex::icase);
  static const std::regex kTrackRe(R"re(^TRACK\s+(\d{1,3})\s+(\S+))re", std::regex::icase);
  static const std::regex kPregapRe(R"re(^PREGAP\s+(\S+))re", std::regex::icase);
  static const std::regex kPostgapRe(R"re(^POSTGAP\s+(\S+))re", std::regex::icase);
  static const std::regex kIndexRe(R"re(^INDEX\s+(\d{1,3})\s+(\S+))re", std::regex::icase);

  Disc disc;
  disc.cuePath = cuePath;
  Track* currentTrack = nullptr;

  std::istringstream lines(text);
  std::string rawLine;
  while (std::getline(lines, rawLine)) {
    const std::string line = trim(rawLine);
    // Nor are there lines this long, which std::regex can run out of stack
    // on.
    constexpr size_t kMaxLine = 4096;
    if (line.empty() || line.size() > kMaxLine) continue;

    std::smatch m;
    if (std::regex_search(line, m, kFileRe)) {
      const std::string fileName = m[1].matched ? m[1].str() : m[2].str();
      disc.files.push_back(resolveBinPath(pathFromUtf8(cuePath).parent_path(), fileName));
      continue;
    }
    if (std::regex_search(line, m, kTrackRe)) {
      if (disc.files.empty()) throw DiscError(DiscError::Code::CueInvalid, "TRACK before any FILE directive.");
      disc.tracks.push_back(Track{});
      currentTrack = &disc.tracks.back();
      currentTrack->number = std::stoi(m[1]);
      currentTrack->mode = m[2];
      currentTrack->sectorSize = sectorSizeFromMode(currentTrack->mode);
      currentTrack->fileIndex = disc.files.size() - 1;
      continue;
    }
    if (std::regex_search(line, m, kPregapRe)) {
      if (!currentTrack) throw DiscError(DiscError::Code::CueInvalid, "PREGAP outside of a TRACK.");
      currentTrack->pregap = parseMsf(m[1]);
      continue;
    }
    if (std::regex_search(line, m, kPostgapRe)) {
      if (!currentTrack) throw DiscError(DiscError::Code::CueInvalid, "POSTGAP outside of a TRACK.");
      currentTrack->postgap = parseMsf(m[1]);
      continue;
    }
    if (std::regex_search(line, m, kIndexRe)) {
      if (!currentTrack) throw DiscError(DiscError::Code::CueInvalid, "INDEX outside of a TRACK.");
      currentTrack->indices[std::stoi(m[1])] = parseMsf(m[2]);
      continue;
    }
    // Other directives (CATALOG, FLAGS, ISRC, TITLE, PERFORMER, ...) ignored.
  }

  if (disc.files.empty()) throw DiscError(DiscError::Code::CueInvalid, "The .cue file has no FILE directive.");
  if (disc.tracks.empty()) throw DiscError(DiscError::Code::CueInvalid, "The .cue file has no tracks.");
  std::error_code ec;
  if (disc.files.size() == 1 && !fs::exists(pathFromUtf8(disc.files.front()), ec)) {
    if (const std::optional<std::string> image = findOnlyImage(pathFromUtf8(cuePath))) disc.files.front() = *image;
  }

  for (const auto& t : disc.tracks) {
    if (t.indices.find(1) == t.indices.end()) {
      throw DiscError(DiscError::Code::CueInvalid, "Track " + std::to_string(t.number) + ": missing INDEX 01.");
    }
  }

  return disc;
}

DiscImage imageLayout(const Disc& disc) {
  DiscImage image;
  image.files = disc.files;

  // Every file's sectors, laid end to end in FILE order ("global" positions).
  std::vector<int64_t> fileStart;
  int64_t total = 0;
  for (const std::string& path : disc.files) {
    std::error_code ec;
    const auto bytes = fs::file_size(pathFromUtf8(path), ec);
    if (ec)
      throw DiscError(DiscError::Code::BinUnreadable, "Unable to open .bin file: " + path + " (" + ec.message() + ")");
    fileStart.push_back(total);
    total += static_cast<int64_t>(bytes / kSectorSize);
  }

  // ISO LBA 0 = the data track's INDEX 01.
  const Track& dataTrack = disc.tracks.front();
  const int64_t origin = fileStart[dataTrack.fileIndex] + dataTrack.indices.at(1);

  // Region boundaries: each file's start, plus the first stored sector of
  // every later track with a PREGAP, or a POSTGAP before it — the disc has
  // that many extra sectors in between, so every ISO LBA from there on is
  // that much further ahead of the file position.
  struct Split {
    int64_t global;
    int64_t gap;
  };
  std::vector<Split> splits;
  splits.reserve(disc.files.size() + disc.tracks.size());
  for (size_t f = 0; f < disc.files.size(); f++) splits.push_back({fileStart[f], 0});
  for (size_t i = 1; i < disc.tracks.size(); i++) {
    const Track& t = disc.tracks[i];
    const int64_t gap = disc.tracks[i - 1].postgap + t.pregap;
    if (gap <= 0) continue;
    const auto idx0 = t.indices.find(0);
    const int64_t firstStored = idx0 != t.indices.end() ? idx0->second : t.indices.at(1);
    splits.push_back({fileStart[t.fileIndex] + firstStored, gap});
  }
  std::stable_sort(splits.begin(), splits.end(), [](const Split& a, const Split& b) { return a.global < b.global; });

  int64_t gapSoFar = 0;
  for (size_t k = 0; k < splits.size(); k++) {
    gapSoFar += splits[k].gap;
    const int64_t start = splits[k].global;
    const int64_t end = k + 1 < splits.size() ? splits[k + 1].global : total;
    if (end <= start) continue;
    size_t file = 0;
    while (file + 1 < fileStart.size() && fileStart[file + 1] <= start) file++;
    image.regions.push_back(ImageRegion{file, start - fileStart[file], start - origin + gapSoFar, end - start});
  }
  return image;
}

}  // namespace vcd
