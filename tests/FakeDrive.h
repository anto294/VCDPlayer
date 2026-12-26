#pragma once

// A disc in a drive, held in memory and read through DiscImage::openDevice
// the way a real one is. Sectors can be made unreadable, the disc ejected.

#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <utility>

#include "Cdxa.h"
#include "DiscError.h"
#include "TestSupport.h"

namespace test {

struct FakeDrive {
  explicit FakeDrive(Image image) : disc(std::move(image)) {}
  FakeDrive(const FakeDrive&) = delete;  // the images it hands out point back at it
  FakeDrive& operator=(const FakeDrive&) = delete;

  Image disc;
  std::set<int64_t> unreadable;
  bool ejected = false;
  std::function<void()> onRead;  // called for every read, before it's served

  // What it was asked for.
  int opened = 0;
  int reads = 0;
  int failedReads = 0;
  int64_t sectorsRead = 0;
  int64_t largestRead = 0;

  vcd::DiscImage image() {
    vcd::DiscImage d;
    d.regions.push_back(vcd::ImageRegion{0, 0, 0, disc.sectors()});
    d.openDevice = [this]() -> std::unique_ptr<vcd::SectorSource> {
      opened++;
      return std::make_unique<Source>(this);
    };
    return d;
  }

 private:
  class Source final : public vcd::SectorSource {
   public:
    explicit Source(FakeDrive* drive) : drive_(drive) {}
    void read(int64_t lba, int64_t count, uint8_t* out) override {
      drive_->reads++;
      if (drive_->onRead) drive_->onRead();
      drive_->largestRead = std::max(drive_->largestRead, count);
      const auto bad = drive_->unreadable.lower_bound(lba);
      const bool scratched = bad != drive_->unreadable.end() && *bad < lba + count;
      if (drive_->ejected || scratched || lba < 0 || lba + count > drive_->disc.sectors()) {
        drive_->failedReads++;
        throw vcd::DiscError(vcd::DiscError::Code::DriveUnreadable, "read error");
      }
      drive_->sectorsRead += count;
      std::memcpy(out, drive_->disc.sector(static_cast<int>(lba)), static_cast<size_t>(count) * vcd::kSectorSize);
    }

   private:
    FakeDrive* drive_;
  };
};

}  // namespace test
