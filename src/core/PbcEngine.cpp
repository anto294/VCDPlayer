#include "PbcEngine.h"

#include <algorithm>
#include <exception>
#include <iterator>
#include <utility>

namespace vcd {

namespace {

constexpr int kPlayForever = -1;
// What one play of a still picture lasts (MpvPlayer has mpv show it for as
// long).
constexpr int64_t kStillMs = 1000;
// How long a digit of a menu number waits for the next one.
constexpr int64_t kDigitEntryMs = 1500;

// Whether a selection node has something to choose. Its choices may all be
// disabled.
bool hasChoices(const PsdDescriptor& d) {
  return std::any_of(d.choices.begin(), d.choices.end(),
                     [](const PsdOfs& choice) { return choice.kind == PsdOfs::Kind::Offset; });
}

// Where a selection node goes when nobody picks anything. Discs routinely
// use nos=0 selection nodes with totime=0 as "play this, then go there", and
// point only timeoutOfs (not nextOfs) at the follow-up list.
std::optional<int64_t> timeoutTarget(const PsdDescriptor& d) {
  PsdOfs target = d.timeoutOfs;
  if (target.kind != PsdOfs::Kind::Offset) target = d.defaultOfs;
  if (target.kind != PsdOfs::Kind::Offset && !hasChoices(d)) target = d.nextOfs;
  if (target.kind != PsdOfs::Kind::Offset) return std::nullopt;
  return target.byteOffset;
}

// How many times a selection node's item plays: `loop`, low 7 bits, where 0
// is for ever. That's for menus: a node with nothing to choose, which goes on
// by itself after a time, would never get there.
int selectionPlays(const PsdDescriptor& d) {
  const int loop = static_cast<int>(static_cast<unsigned>(d.loop) & 0x7fu);
  if (loop > 0) return loop;
  const bool goesOn = totimeToMs(d.totime) && timeoutTarget(d);
  return !hasChoices(d) && goesOn ? 1 : kPlayForever;
}

}  // namespace

PbcEngine::PbcEngine(VcdInfo info, EntriesFile entriesFile, std::vector<uint8_t> lot, std::vector<uint8_t> psd,
                     std::map<int, StreamRef> trackStreams, std::map<int, StreamRef> segmentStreams,
                     IPlaybackSink* sink, ITimerHost* timerHost)
    : info_(std::move(info)),
      entriesFile_(std::move(entriesFile)),
      lot_(std::move(lot)),
      psd_(std::move(psd)),
      trackStreams_(std::move(trackStreams)),
      segmentStreams_(std::move(segmentStreams)),
      sink_(sink),
      timerHost_(timerHost) {}

bool PbcEngine::pbcAvailable() const { return !lot_.empty() && !psd_.empty(); }

void PbcEngine::start() {
  ended_ = false;
  stopped_ = false;
  paused_ = false;
  immediateJumps_ = 0;
  lastTrack_ = 0;
  if (!sinkInUse_) playing_ = {};
  currentDescriptor_.reset();
  plainTrack_.reset();
  if (pbcAvailable()) {
    goTo(lotPsdByteOffset(lot_, 1, info_.offsetMultiplier));
  } else {
    // Track 2 normally, but a .cue can leave tracks out.
    playPlainTrack(trackStreams_.empty() ? 0 : trackStreams_.begin()->first);
  }
}

std::optional<int> PbcEngine::neighborTrack(int trackNumber, bool next) const {
  const auto it = next ? trackStreams_.upper_bound(trackNumber) : trackStreams_.lower_bound(trackNumber);
  if (next) return it != trackStreams_.end() ? std::optional<int>(it->first) : std::nullopt;
  return it != trackStreams_.begin() ? std::optional<int>(std::prev(it)->first) : std::nullopt;
}

void PbcEngine::playPlainTrack(int trackNumber, bool goingBack) {
  const auto it = trackStreams_.find(trackNumber);
  if (it == trackStreams_.end()) {
    end();
    return;
  }
  // Prev after the last track has ended (End keeps plainTrack_) plays
  // again: the disc is no longer over.
  ended_ = false;
  cancelWait();
  plainTrack_ = trackNumber;
  load(it->second);
  goingBack_ = goingBack;
  notify();
}

std::optional<PsdDescriptor> PbcEngine::listAt(int64_t byteOffset) const {
  try {
    PsdDescriptor d = readPsdDescriptor(psd_, byteOffset, info_.offsetMultiplier);
    if (d.type != PsdType::Unknown) return d;
    return std::nullopt;
  } catch (const std::exception&) {
    // Past the end of PSD.VCD, or cut short by it. That's no reason for an
    // exception in the UI and timer callbacks that all this runs in.
    return std::nullopt;
  }
}

void PbcEngine::goOnWithoutMenus() {
  currentDescriptor_.reset();
  currentOffset_ = -1;
  if (const std::optional<int> next = neighborTrack(lastTrack_, true)) {
    playPlainTrack(*next);
  } else {
    end();
  }
}

void PbcEngine::goTo(std::optional<int64_t> byteOffset) {
  listOver_ = false;
  cancelWait();
  timerHost_->cancelTimeout(TimerId::DigitEntry);
  pendingNumber_ = -1;
  const std::optional<PsdDescriptor> list = byteOffset ? listAt(*byteOffset) : std::nullopt;
  if (!byteOffset || !list) {
    goOnWithoutMenus();
    return;
  }
  plainTrack_.reset();
  hasItem_ = false;
  endsAgain_ = false;
  const PsdDescriptor& d = *list;
  currentDescriptor_ = d;
  currentOffset_ = *byteOffset;

  if (d.type == PsdType::End) {
    end();
    return;
  }

  if (d.type == PsdType::Playlist) {
    playlistIndex_ = -1;
    notify();
    playNextPlaylistItem();
    return;
  }

  // Selection: only once its item is done playing does the totime wait (and
  // then the jump to the timeout list) start.
  selectionPlaysLeft_ = selectionPlays(d);
  notify();
  if (playItemRef(d.item.ref)) return;
  leaveOnlyPicture();
  if (d.item.ref.kind == ItemRef::Kind::None) {
    startSelectionWait();  // nothing to play: wait right away
  } else {
    selectionItemOver(ItemEnd::Unplayable);  // it isn't on the disc
  }
}

void PbcEngine::goToChosen(int64_t byteOffset) {
  if (!listAt(byteOffset)) return;
  paused_ = false;
  goTo(byteOffset);
}

void PbcEngine::playNextPlaylistItem() {
  if (!currentDescriptor_ || currentDescriptor_->type != PsdType::Playlist) return;
  const PsdDescriptor& d = *currentDescriptor_;
  while (++playlistIndex_ < static_cast<int>(d.items.size())) {
    const ItemRef& item = d.items[playlistIndex_].ref;
    if (playItemRef(item)) return;
    // "Play nothing" is an item like the others, just its wait. Those that
    // can't be resolved are skipped, like a player would.
    if (item.kind == ItemRef::Kind::None && totimeToMs(d.delayTime).value_or(0) > 0) {
      leaveOnlyPicture();
      waitAfterPlaylistItem();
      return;
    }
  }

  // A list with no items at all is a pause as well.
  if (d.items.empty() && playlistIndex_ == 0 && totimeToMs(d.delayTime).value_or(0) > 0) {
    leaveOnlyPicture();
    waitAfterPlaylistItem();
    return;
  }

  // Whole list played. With a wait of 255 it stays there until the user
  // does something.
  if (!itemOver_) leaveOnlyPicture();
  if (d.nextOfs.kind != PsdOfs::Kind::Offset) {
    nothingFollows();
  } else if (totimeToMs(d.delayTime)) {
    jumpImmediately(d.nextOfs.byteOffset);
  }
}

void PbcEngine::nothingFollows() {
  // As far as the disc goes, that's its end, and Play starts it over. But the
  // last picture stays, and Return still leads to the menu.
  listOver_ = true;
  notify();
}

void PbcEngine::waitAfterPlaylistItem() {
  if (!currentDescriptor_) return;
  // Without end (255), it's taken to be about the list: held after its
  // first item, the others would never play.
  const int64_t waitMs = totimeToMs(currentDescriptor_->delayTime).value_or(0);
  if (waitMs == 0) {
    goOn([this]() { playNextPlaylistItem(); });
    return;
  }
  startWait(waitMs, [this]() { playNextPlaylistItem(); });
}

void PbcEngine::startSelectionWait(int64_t extraMs) {
  if (!currentDescriptor_ || currentDescriptor_->type != PsdType::Selection) return;
  const PsdDescriptor& d = *currentDescriptor_;
  const std::optional<int64_t> target = timeoutTarget(d);
  if (!target) {
    if (!hasChoices(d)) nothingFollows();
    return;
  }
  const std::optional<int64_t> totimeMs = totimeToMs(d.totime);
  if (!totimeMs) return;  // totime 255: wait for a choice indefinitely
  const int64_t offset = *target;
  const int64_t waitMs = *totimeMs + extraMs;
  if (waitMs == 0 && pendingNumber_ < 0) {
    goOn([this, offset]() { jumpImmediately(offset); });
  } else {
    startWait(waitMs, [this, offset]() { timeOut(offset); });
  }
}

void PbcEngine::timeOut(int64_t byteOffset) {
  if (pendingNumber_ < 0) {
    goTo(byteOffset);
  } else {
    // A number is being typed, which may well be a choice: that comes first.
    startWait(kDigitEntryMs, [this, byteOffset]() { timeOut(byteOffset); });
  }
}

void PbcEngine::goOn(const std::function<void()>& then) {
  if (paused_) {
    startWait(0, then);  // held, like any wait
  } else {
    then();
  }
}

void PbcEngine::startWait(int64_t ms, std::function<void()> then) {
  wait_ = Wait{ms, std::move(then), paused_ ? Wait::State::Held : Wait::State::Running};
  if (paused_) {
    timerHost_->cancelTimeout(TimerId::Navigation);
    if (onWaitingChanged) onWaitingChanged();
    return;
  }
  timerHost_->scheduleTimeout(TimerId::Navigation, ms, [this]() {
    if (!wait_) return;
    const std::function<void()> go = std::move(wait_->then);
    wait_.reset();
    immediateJumps_ = 0;  // time has passed: not a chain of jumps gone wild
    if (onWaitingChanged) onWaitingChanged();
    go();
  });
  if (onWaitingChanged) onWaitingChanged();
}

void PbcEngine::suspendWait(Wait::State state) {
  if (!wait_) return;
  timerHost_->cancelTimeout(TimerId::Navigation);
  wait_->state = state;
  if (onWaitingChanged) onWaitingChanged();
}

void PbcEngine::cancelWait() {
  if (!wait_) return;
  timerHost_->cancelTimeout(TimerId::Navigation);
  wait_.reset();
  if (onWaitingChanged) onWaitingChanged();
}

void PbcEngine::jumpImmediately(int64_t byteOffset) {
  // A zero wait jumps synchronously, so a loop of nodes that have nothing
  // to play (item missing, or a playlist of unresolvable items) would
  // recurse until the stack overflows. Real discs chain at most a few such
  // nodes; anything longer is a cycle, and the disc ends there.
  constexpr int kMaxImmediateJumps = 64;
  if (++immediateJumps_ > kMaxImmediateJumps) {
    end();
    return;
  }
  goTo(byteOffset);
}

std::optional<StreamRef> PbcEngine::streamOf(const ItemRef& itemRef) const {
  if (itemRef.kind == ItemRef::Kind::Track) {
    const auto it = trackStreams_.find(itemRef.track);
    if (it != trackStreams_.end()) return it->second;
  }

  if (itemRef.kind == ItemRef::Kind::Segment) {
    const auto it = segmentStreams_.find(itemRef.segmentNumber);
    if (it != segmentStreams_.end()) return it->second;
  }

  if (itemRef.kind == ItemRef::Kind::Entry) {
    if (itemRef.entryIndex < 0 || static_cast<size_t>(itemRef.entryIndex) >= entriesFile_.entries.size()) {
      return std::nullopt;
    }
    const EntriesEntry& entry = entriesFile_.entries[itemRef.entryIndex];
    const auto it = trackStreams_.find(entry.track);
    if (it == trackStreams_.end()) return std::nullopt;
    const int64_t startSector = std::max<int64_t>(0, entry.isoLba - it->second.lba);
    // An entry past the end of the track it names (inconsistent ENTRIES.VCD)
    // would make an empty or negative-length stream: treat it as unplayable.
    if (startSector >= it->second.sectorCount) return std::nullopt;
    return StreamRef{it->second.lba + startSector, it->second.sectorCount - startSector};
  }

  return std::nullopt;  // None/Unknown: nothing to play
}

bool PbcEngine::playItemRef(const ItemRef& itemRef) {
  const std::optional<StreamRef> stream = streamOf(itemRef);
  if (stream) load(*stream);
  return stream.has_value();
}

void PbcEngine::onEof(ItemEnd how) {
  itemOver_ = true;
  if (wait_ && wait_->state == Wait::State::AfterItem) {
    startWait(wait_->ms, wait_->then);
    return;
  }
  if (std::exchange(endsAgain_, false)) {
    nothingFollows();
    return;
  }
  if (!hasItem_) return;  // a picture left by a node before: not this one's
  if (plainTrack_) {
    // No PBC: simply advance to the next video track. One that can't be read
    // is passed over the way the user was going.
    const bool back = how == ItemEnd::Unplayable && goingBack_ && neighborTrack(*plainTrack_, false);
    const std::optional<int> next = neighborTrack(*plainTrack_, !back);
    goOn([this, next, back]() { next ? playPlainTrack(*next, back) : end(); });
    return;
  }

  if (!currentDescriptor_) return;
  const PsdDescriptor& d = *currentDescriptor_;
  if (d.type == PsdType::Playlist) {
    if (how == ItemEnd::Unplayable) {
      goOn([this]() { playNextPlaylistItem(); });  // skipped, like the ones that can't be resolved
    } else {
      waitAfterPlaylistItem();
    }
    return;
  }
  if (d.type == PsdType::Selection) selectionItemOver(how);
}

void PbcEngine::selectionItemOver(ItemEnd how) {
  // Replay the item until its loop count runs out, then start waiting
  // (once: a stray EOF after that must not restart the item).
  if (!currentDescriptor_ || selectionPlaysLeft_ == 0) return;
  if (selectionPlaysLeft_ != kPlayForever) selectionPlaysLeft_--;
  if (how == ItemEnd::Played && selectionPlaysLeft_ != 0) {
    goOn([this]() { playItemRef(currentDescriptor_->item.ref); });
    return;
  }
  // Nothing to replay: that was the last time, or it's a still picture,
  // which is there already and would only flicker, or it can't be read, and
  // won't be the next time either. For ever, a menu just stays, open for a
  // choice.
  const int left = std::exchange(selectionPlaysLeft_, 0);
  if (left == kPlayForever) {
    if (!canChoose()) startSelectionWait();
    return;
  }
  // The still's other plays take their time all the same. So does what can't
  // be read, as if it were one, when there's something to choose meanwhile:
  // the time to choose may be all in the item, with no wait after it.
  int64_t playsMs = 0;
  if (how == ItemEnd::Still) playsMs = left * kStillMs;
  if (how == ItemEnd::Unplayable && canChoose()) playsMs = (left + 1) * kStillMs;
  startSelectionWait(playsMs);
}

void PbcEngine::onPlayingAgain() {
  if (!sinkInUse_ || !itemOver_) return;
  itemOver_ = false;
  if (std::exchange(listOver_, false)) {
    endsAgain_ = true;
    notify();
  }
  if (!wait_) return;
  // What was about to follow, follows its next end. The disc was going on,
  // so this plays, rather than sit paused as the player leaves an item that
  // has ended; unless Pause was holding it.
  const bool goingOn = isWaiting();
  suspendWait(Wait::State::AfterItem);
  if (goingOn) sink_->play();
}

void PbcEngine::onRemoteButton(RemoteButton btn, int number) {
  immediateJumps_ = 0;  // a key press starts a new chain of jumps
  const std::optional<PsdDescriptor>& d = currentDescriptor_;
  if (btn == RemoteButton::Number) {
    if (!d || d->type != PsdType::Selection || d->choices.empty() || number < 0 || number > 9) return;
    // Choices are numbered bsn .. bsn+nos-1 and can need more than one
    // digit (10+ choices are common on karaoke discs). Digits accumulate;
    // the number is committed as soon as no further digit could still
    // make a valid choice, otherwise after a short pause, like the
    // numeric entry of a hardware player.
    const int lastChoice = d->bsn + static_cast<int>(d->choices.size()) - 1;
    pendingNumber_ = (pendingNumber_ < 0 ? 0 : pendingNumber_ * 10) + number;
    timerHost_->cancelTimeout(TimerId::DigitEntry);
    if (pendingNumber_ * 10 > lastChoice) {
      commitTypedNumber();
    } else {
      timerHost_->scheduleTimeout(TimerId::DigitEntry, kDigitEntryMs, [this]() { commitTypedNumber(); });
    }
    return;
  }
  if (plainTrack_ && (btn == RemoteButton::Next || btn == RemoteButton::Prev || btn == RemoteButton::Return)) {
    // Sequential playback (no PBC, or after jumpToEntry()): Next/Prev step
    // through the tracks, Return goes (back) to the disc's PBC menu.
    if (btn == RemoteButton::Return) {
      if (pbcAvailable()) start();
      return;
    }
    // Prev on the first track restarts it; Next on the last does nothing.
    if (const std::optional<int> target = neighborTrack(*plainTrack_, btn == RemoteButton::Next)) {
      playPlainTrack(*target, btn == RemoteButton::Prev);
    } else if (btn == RemoteButton::Prev) {
      playPlainTrack(*plainTrack_);
    }
    return;
  }
  if (btn == RemoteButton::Next && d && d->nextOfs.kind == PsdOfs::Kind::Offset) {
    if (canChoose() || listAt(d->nextOfs.byteOffset)) {
      goToChosen(d->nextOfs.byteOffset);
    } else {
      nextWithoutList();
    }
    return;
  }
  if (btn == RemoteButton::Prev && d && d->prevOfs.kind == PsdOfs::Kind::Offset) {
    goToChosen(d->prevOfs.byteOffset);
    return;
  }
  if (btn == RemoteButton::Return && d && d->returnOfs.kind == PsdOfs::Kind::Offset) {
    goToChosen(d->returnOfs.byteOffset);
    return;
  }
  if (btn == RemoteButton::Play) {
    paused_ = false;
    if (stopped_ || ended_ || listOver_) {
      start();
    } else if (wait_ && wait_->state == Wait::State::Held) {
      startWait(wait_->ms, wait_->then);
    } else {
      sink_->play();
    }
    return;
  }
  if (btn == RemoteButton::Stop) {
    cancelWait();
    timerHost_->cancelTimeout(TimerId::DigitEntry);
    pendingNumber_ = -1;
    currentDescriptor_.reset();
    plainTrack_.reset();
    hasItem_ = false;
    listOver_ = false;
    stopped_ = true;
    sinkInUse_ = false;
    sink_->stop();
    notify();
    return;
  }
  if (btn == RemoteButton::Pause) {
    paused_ = true;
    if (isWaiting()) suspendWait(Wait::State::Held);
    sink_->pause();
    return;
  }
}

bool PbcEngine::isSomethingElse(const PsdItem& item) const {
  const std::optional<StreamRef> stream = streamOf(item.ref);
  return stream && stream->lba != playing_.streamLba;
}

void PbcEngine::nextWithoutList() {
  if (!currentDescriptor_) return;
  const PsdDescriptor& d = *currentDescriptor_;
  const auto isElse = [this](const PsdItem& item) { return isSomethingElse(item); };
  if (d.type == PsdType::Playlist) {
    const auto rest = d.items.begin() + std::min(playlistIndex_ + 1, static_cast<int>(d.items.size()));
    const auto next = std::find_if(rest, d.items.end(), isElse);
    if (next != d.items.end()) {
      cancelWait();
      paused_ = false;
      playlistIndex_ = static_cast<int>(next - d.items.begin()) - 1;
      playNextPlaylistItem();
      return;
    }
  } else if (const std::optional<int64_t> target = timeoutTarget(d)) {
    if (const std::optional<PsdDescriptor> list = listAt(*target); list && list->type != PsdType::End) {
      // A play list counts by what it begins with.
      const auto isThere = [this](const PsdItem& item) { return streamOf(item.ref).has_value(); };
      const auto first = std::find_if(list->items.begin(), list->items.end(), isThere);
      if (hasChoices(*list) || isElse(list->item) || (first != list->items.end() && isElse(*first))) {
        goToChosen(*target);
        return;
      }
    }
  }
  // While something plays, or is to follow anyway, that's better than the
  // disc's end.
  const bool goesOn = wait_ || (sinkInUse_ && !itemOver_);
  if (goesOn && !neighborTrack(lastTrack_, true)) return;
  cancelWait();
  paused_ = false;
  goOnWithoutMenus();
}

void PbcEngine::commitTypedNumber() {
  const int number = pendingNumber_;
  pendingNumber_ = -1;
  const std::optional<PsdDescriptor>& d = currentDescriptor_;
  if (!d || d->type != PsdType::Selection || number < 0) return;
  const int index = number - d->bsn;
  if (index < 0 || index >= static_cast<int>(d->choices.size())) return;
  const PsdOfs& choice = d->choices[index];
  if (choice.kind == PsdOfs::Kind::Offset) goToChosen(choice.byteOffset);
}

void PbcEngine::end() {
  ended_ = true;
  currentDescriptor_.reset();
  // The disc can end while an item is still playing (Next into an End
  // list, a corrupt offset): stop it, so End never has a video running.
  if (sinkInUse_) sink_->stop();
  sinkInUse_ = false;
  hasItem_ = false;
  notify();
}

void PbcEngine::load(const StreamRef& stream, double startSeconds) {
  immediateJumps_ = 0;  // something plays: any chain of empty nodes is over
  hasItem_ = true;
  endsAgain_ = false;
  playing_ = ResumePoint{stream.lba, stream.sectorCount};
  if (plainTrack_) {
    playing_.plainTrack = *plainTrack_;
  } else if (currentDescriptor_) {
    playing_.psdOffset = currentOffset_;
    if (currentDescriptor_->type == PsdType::Playlist) playing_.playlistIndex = playlistIndex_;
  }
  for (const auto& [number, track] : trackStreams_) {
    if (stream.lba >= track.lba && stream.lba < track.lba + track.sectorCount) lastTrack_ = number;
  }
  listOver_ = false;
  itemOver_ = false;
  goingBack_ = false;
  sinkInUse_ = true;
  paused_ = false;  // see sink_->play() below
  sink_->loadAndPlay(stream.lba, stream.sectorCount, startSeconds);
  sink_->play();
}

void PbcEngine::leaveOnlyPicture() {
  if (sinkInUse_ && !itemOver_ && !sink_->showsStill()) {
    sinkInUse_ = false;
    sink_->stop();
  }
  hasItem_ = false;
}

bool PbcEngine::isKnownStream(int64_t lba, int64_t sectors) const {
  if (sectors <= 0) return false;
  for (const auto* streams : {&trackStreams_, &segmentStreams_}) {
    for (const auto& [number, s] : *streams) {
      if (lba >= s.lba && lba + sectors <= s.lba + s.sectorCount) return true;
    }
  }
  return false;
}

void PbcEngine::jumpToEntry(int entryIndex) {
  if (entryIndex < 0 || static_cast<size_t>(entryIndex) >= entriesFile_.entries.size()) return;
  const EntriesEntry& entry = entriesFile_.entries[entryIndex];
  const auto it = trackStreams_.find(entry.track);
  if (it == trackStreams_.end() || it->second.sectorCount <= 0) return;
  cancelWait();
  timerHost_->cancelTimeout(TimerId::DigitEntry);
  pendingNumber_ = -1;
  ended_ = false;
  stopped_ = false;
  currentDescriptor_.reset();
  currentOffset_ = -1;
  plainTrack_ = entry.track;
  if (entry.trackSeconds >= 0) {
    // The whole track, started at the chapter's time: the position and
    // seek bar then cover the whole track rather than a fragment of it,
    // and seeking back before the chapter works.
    load(it->second, entry.trackSeconds);
  } else {
    // Chapter time unknown (no readable MPEG timestamps): start the stream
    // right at the chapter's sector instead.
    const int64_t startSector = std::clamp<int64_t>(entry.isoLba - it->second.lba, 0, it->second.sectorCount - 1);
    load(StreamRef{it->second.lba + startSector, it->second.sectorCount - startSector});
  }
  notify();
}

std::optional<PbcEngine::ResumePoint> PbcEngine::resumePoint() const {
  if (!sinkInUse_ || state().kind != State::Kind::Playing) return std::nullopt;
  return playing_;
}

bool PbcEngine::resume(const ResumePoint& p, double startSeconds) {
  if (!isKnownStream(p.streamLba, p.streamSectors)) return false;
  std::optional<PsdDescriptor> d;
  if (p.plainTrack > 0) {
    if (!trackStreams_.count(p.plainTrack)) return false;
  } else {
    if (!pbcAvailable()) return false;
    d = listAt(p.psdOffset);
    if (!d) return false;
    if (d->type == PsdType::Playlist) {
      if (p.playlistIndex < 0 || p.playlistIndex >= static_cast<int>(d->items.size())) return false;
    } else if (d->type != PsdType::Selection) {
      return false;
    }
  }

  cancelWait();
  timerHost_->cancelTimeout(TimerId::DigitEntry);
  pendingNumber_ = -1;
  ended_ = false;
  stopped_ = false;
  if (p.plainTrack > 0) {
    currentDescriptor_.reset();
    currentOffset_ = -1;
    plainTrack_ = p.plainTrack;
  } else {
    plainTrack_.reset();
    // Its loop count isn't kept: this is the last time, unless they're endless.
    if (d && d->type == PsdType::Selection) {
      selectionPlaysLeft_ = selectionPlays(*d) == kPlayForever ? kPlayForever : 1;
    }
    currentDescriptor_ = std::move(d);
    currentOffset_ = p.psdOffset;
    playlistIndex_ = p.playlistIndex;
  }
  load(StreamRef{p.streamLba, p.streamSectors}, startSeconds);
  notify();
  return true;
}

bool PbcEngine::canChoose() const {
  return currentDescriptor_ && currentDescriptor_->type == PsdType::Selection && hasChoices(*currentDescriptor_);
}

void PbcEngine::notify() {
  if (onStateChanged) onStateChanged(state());
}

PbcEngine::State PbcEngine::state() const {
  if (stopped_) return State{State::Kind::Stopped, 0};
  if (ended_ || listOver_) return State{State::Kind::End, 0};
  if (plainTrack_) return State{State::Kind::Playing, 0};
  if (!currentDescriptor_) return State{State::Kind::Loading, 0};
  if (canChoose()) {
    return State{State::Kind::Menu, static_cast<int>(currentDescriptor_->choices.size()), currentDescriptor_->bsn};
  }
  return State{State::Kind::Playing, 0};
}

}  // namespace vcd
