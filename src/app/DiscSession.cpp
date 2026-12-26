#include "DiscSession.h"

#include <QThread>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "../core/DiscError.h"
#include "../core/DrivePatience.h"
#include "../mpv/MpvPlayer.h"

namespace {

// What lasts less is a still picture.
constexpr double kStillSeconds = 0.5;

}  // namespace

DiscSession::DiscSession(MpvPlayer* player, QObject* parent) : QObject(parent), player_(player) {
  registry_.installOn(player_->handle());

  for (PendingTimer* t : {&navigationTimer_, &digitEntryTimer_}) {
    t->timer = new QTimer(this);
    t->timer->setSingleShot(true);
    connect(t->timer, &QTimer::timeout, this, [this, t]() {
      if (!t->cb) return;
      if (pbc_->canChoose()) failures_.menuOpen = true;
      const std::function<void()> cb = std::move(t->cb);
      t->cb = nullptr;
      cb();
    });
  }

  connect(player_, &MpvPlayer::propertyChanged, this, &DiscSession::onMpvPropertyChanged);
  connect(player_, &MpvPlayer::endFile, this, &DiscSession::onMpvEndFile);
  connect(player_, &MpvPlayer::fileLoaded, this, &DiscSession::onMpvFileLoaded);
}

DiscSession::~DiscSession() {
  // What's still running in the background must not outlive the program's
  // own objects. It ends with the drive's current command, seconds at worst.
  constexpr int kMaxWaitMs = 10000;
  cancelDriveOpen();
  if (discCheck_) discCheck_->dropped = true;  // telling no one: they're going as well
  for (QThread* thread : std::as_const(background_)) {
    if (thread->wait(kMaxWaitMs)) delete thread;
  }
}

QString DiscSession::describe(vcd::DiscError::Code code) {
  using Code = vcd::DiscError::Code;
  switch (code) {
    case Code::CueUnreadable:
      return tr("The .cue file can't be opened.");
    case Code::CueInvalid:
      return tr("The .cue file isn't valid.");
    case Code::BinUnreadable:
      return tr("The disc image (.bin) is missing or can't be read. It must be in the same folder as the .cue.");
    case Code::UnsupportedFormat:
      return tr("This disc image format isn't supported.");
    case Code::NotVideoCd:
      return tr("This doesn't look like a Video CD.");
    case Code::CorruptImage:
      return tr("The disc image is damaged or incomplete.");
    case Code::NoDisc:
    case Code::DriveNotReady:
      return tr("There's no disc in the drive, or it isn't ready yet.");
    case Code::DriveUnreadable:
    case Code::WrongKindOfDisc:
      return tr("The drive can't be opened, or can't read the disc in it.");
  }
  return {};
}

QString DiscSession::errorText(const vcd::DiscError& e) {
  return tr("%1\n\nDetails: %2").arg(describe(e.code()), QString::fromStdString(e.detail()));
}

bool DiscSession::openDiscPath(const QString& cuePath, QString* errorMessage) {
  cancelDriveOpen();
  if (isLookingForDisc()) dropDiscCheck();
  vcd::LoadedDisc loaded;
  try {
    loaded = vcd::loadDisc(cuePath.toStdString());
  } catch (const vcd::DiscError& e) {
    if (errorMessage) *errorMessage = errorText(e);
    return false;
  } catch (const std::exception& e) {
    if (errorMessage) *errorMessage = QString::fromUtf8(e.what());
    return false;
  }
  adopt(std::move(loaded), cuePath, false);
  return true;
}

void DiscSession::cancelDriveOpen() {
  if (driveOpenCancelled_) *driveOpenCancelled_ = true;
  driveOpenCancelled_.reset();
}

QThread* DiscSession::runInBackground(std::function<void()> work, std::function<void()> done) {
  QThread* thread = QThread::create(std::move(work));
  background_.append(thread);
  connect(thread, &QThread::finished, this, [this, thread, done = std::move(done)]() {
    background_.removeOne(thread);
    thread->deleteLater();
    done();
  });
  thread->start();
  return thread;
}

#ifdef VCDPLAYER_HAVE_CD_DRIVES

void DiscSession::findDrives(DrivesFound found) {
  awaitingDrives_.push_back(std::move(found));
  if (awaitingDrives_.size() > 1) return;  // already looking
  auto drives = std::make_shared<std::vector<vcd::DriveInfo>>();
  auto answer = [this, drives]() {
    for (const DrivesFound& f : std::exchange(awaitingDrives_, {})) f(*drives);
  };
  QThread* thread = runInBackground([drives]() { *drives = vcd::listDrives(); }, answer);
  // Normally over in no time: waiting a moment spares the caller an empty
  // list that fills up right after.
  constexpr int kMomentMs = 150;
  if (thread->wait(kMomentMs)) answer();
}

void DiscSession::openDrive(const QString& device) {
  cancelDriveOpen();
  if (isLookingForDisc()) dropDiscCheck();
  struct Result {
    std::optional<vcd::LoadedDisc> disc;
    std::optional<vcd::DiscError> error;
    std::string failure;
  };
  auto result = std::make_shared<Result>();
  auto cancelled = std::make_shared<std::atomic<bool>>(false);
  driveOpenCancelled_ = cancelled;
  runInBackground(
      [result, cancelled, path = device.toStdString()]() {
        try {
          result->disc = vcd::loadDiscFromDrive(path, cancelled);
        } catch (const vcd::DiscError& e) {
          result->error = e;
        } catch (const std::exception& e) {
          result->failure = e.what();
        }
      },
      [this, result, cancelled, device]() {
        if (*cancelled) {
          emit driveOpenFinished(false, {});
          return;
        }
        driveOpenCancelled_.reset();
        if (!result->disc) {
          emit driveOpenFinished(false,
                                 result->error ? errorText(*result->error) : QString::fromStdString(result->failure));
          return;
        }
        adopt(std::move(*result->disc), device, true);
        emit driveOpenFinished(true, {});
      });
}

#endif

void DiscSession::adopt(vcd::LoadedDisc loaded, const QString& source, bool fromDrive) {
  cancelAllTimeouts();
  // The new engine knows nothing of what the old one loaded, so it could
  // not stop it (e.g. a disc that ends at once, or during the resume
  // prompt): stop the old disc's item here.
  if (pbc_) stop();
  pbc_.reset();
  failures_ = {};
  dropDiscCheck();
  disc_ = std::move(loaded);
  source_ = source;
  fromDrive_ = fromDrive;
  places_ = vcd::PlaceTracker(disc_->trackStreams);

  pbc_ = std::make_unique<vcd::PbcEngine>(disc_->info, disc_->entriesFile, disc_->lot, disc_->psd, disc_->trackStreams,
                                          disc_->segmentStreams, this, this);
  pbc_->onStateChanged = [this](const vcd::PbcEngine::State& s) {
    // Something else plays already: a chapter, or the menu that Return led to.
    if (isLookingForDisc() && !isIdle()) {
      discCheck_->toStart = false;
      emit lookingForDiscChanged();
    }
    places_.onState(s.kind);
    emit stateChanged(static_cast<int>(s.kind), s.choiceCount, s.firstChoice);
  };
  pbc_->onWaitingChanged = [this]() { emit waitingChanged(); };

  emit waitingChanged();
  emit discLoaded(QString::fromStdString(disc_->volumeId), pbc_->pbcAvailable());
}

void DiscSession::start() {
  onUserActed();
  places_.onStart();
  if (pbc_) pbc_->start();
}

bool DiscSession::isIdle() const {
  if (!pbc_) return true;
  const auto kind = pbc_->state().kind;
  return kind == vcd::PbcEngine::State::Kind::Stopped || kind == vcd::PbcEngine::State::Kind::End;
}

void DiscSession::sendRemoteButton(vcd::RemoteButton btn, int number) {
  using vcd::RemoteButton;
  if (!pbc_) return;
  onUserActed();
  if (btn == RemoteButton::Play && isIdle()) {
    if (driveOpenCancelled_) return;  // the disc being opened starts by itself
    // A film of two discs: the first one is over, the second is put in, and
    // Play pressed.
    if (fromDrive_) {
      checkDisc(true);
    } else {
      emit startRequested();
    }
    return;
  }
  if (btn == RemoteButton::Stop || (btn == RemoteButton::Pause && isLookingForDisc())) dropDiscCheck();
  const bool rested = hasRested();
  pbc_->onRemoteButton(btn, number);
  if (rested && btn != RemoteButton::Stop) checkDisc();
}

void DiscSession::jumpToChapter(int index) {
  if (!pbc_) return;
  const bool rested = hasRested();
  onUserActed();
  pbc_->jumpToEntry(index);
  if (rested) checkDisc();
}

bool DiscSession::hasRested() const {
  constexpr int kTimeToChangeDiscMs = 4000;
  return fromDrive_ && idleSince_.isValid() && idleSince_.hasExpired(kTimeToChangeDiscMs);
}

bool DiscSession::resume(const vcd::PbcEngine::ResumePoint& point, double startSeconds) {
  onUserActed();
  places_.onStart();
  return pbc_ && pbc_->resume(point, startSeconds);
}

void DiscSession::loadAndPlay(int64_t lba, int64_t sectorCount, double startSeconds) {
  if (!disc_) return;
  heldEnd_.reset();
  places_.onLoading(pbc_->resumePoint(), startSeconds);
  const vcd::VcdStreamRegistry::Stream stream = registry_.registerStream(disc_->image, lba, sectorCount);
  itemBroken_ = stream.broken;
  // mpv reads "start" when the file loads, so it must be (re)set for every
  // load: a resume position must not stick to the items after it.
  player_->setPropertyString("start",
                             startSeconds > 0 ? QString::number(startSeconds, 'f', 3) : QStringLiteral("none"));
  // How far ahead mpv reads (its default is 1 second): enough of a margin
  // for a drive to get over a scratch or a seek without the video stalling.
  player_->setPropertyString("demuxer-readahead-secs", fromDrive_ ? QStringLiteral("15") : QStringLiteral("1"));
  currentEntryId_ = player_->loadFile(QString::fromStdString(stream.uri));
}

void DiscSession::play() { player_->setPropertyFlag("pause", false); }

void DiscSession::pause() { player_->setPropertyFlag("pause", true); }

void DiscSession::stop() {
  // Unloads the item; that never sets eof-reached, so it isn't mistaken for
  // the item finishing. Nor must an error that's on its way.
  player_->command({"stop"});
  currentEntryId_ = -1;
  heldEnd_.reset();
  places_.onUnloaded();
}

bool DiscSession::showsStill() const {
  // Its length gives it away, a frame's, which mpv knows once it has the
  // file open. (In this order: the length mustn't be the file before's.)
  if (!player_->isOnLoadedFile()) return false;
  const QVariant length = player_->getProperty("duration");
  return length.isValid() && length.toDouble() < kStillSeconds;
}

DiscSession::PendingTimer& DiscSession::timerFor(vcd::TimerId id) {
  return id == vcd::TimerId::DigitEntry ? digitEntryTimer_ : navigationTimer_;
}

void DiscSession::scheduleTimeout(vcd::TimerId id, int64_t ms, std::function<void()> cb) {
  PendingTimer& t = timerFor(id);
  t.cb = std::move(cb);
  t.timer->start(static_cast<int>(ms));
}

void DiscSession::cancelTimeout(vcd::TimerId id) {
  PendingTimer& t = timerFor(id);
  t.timer->stop();
  t.cb = nullptr;
}

void DiscSession::cancelAllTimeouts() {
  cancelTimeout(vcd::TimerId::Navigation);
  cancelTimeout(vcd::TimerId::DigitEntry);
}

void DiscSession::onMpvPropertyChanged(const QString& name, const QVariant& value) {
  if (name == QStringLiteral("core-idle")) {
    if (!value.toBool()) {
      idleSince_.invalidate();
    } else if (!idleSince_.isValid()) {
      idleSince_.start();
    }
  }
  if (name == QStringLiteral("time-pos") && player_->isOnLoadedFile()) {
    // Asked again: the change may have been the file before's.
    const QVariant now = player_->getProperty("time-pos");
    if (now.isValid()) places_.onPosition(now.toDouble());
  }
  // An item playing to its end: eof-reached, not end-file, because of
  // keep-open=yes (see MpvPlayer's constructor). It goes back to false
  // when the next item loads, so each item reports its end once. It reaches
  // us queued, though: if a key press has made the engine load another item
  // meanwhile, the end of the one before must not skip that.
  if (name != QStringLiteral("eof-reached") || !value.isValid() || !pbc_ || !player_->isOnLoadedFile()) return;
  const bool over = player_->getProperty("eof-reached").toBool();
  if (over != value.toBool()) return;  // it changed again, which is on its way
  if (!over) {
    // If it was over: a seek back.
    heldEnd_.reset();
    places_.onPlayingAgain();
    pbc_->onPlayingAgain();
    return;
  }
  // Or it ended where it started, whatever its length is said to be: with no
  // timestamps, or two pictures in it (normal and high resolution), of which
  // only one is shown.
  const bool still = showsStill() || player_->getProperty("time-pos").toDouble() < kStillSeconds;
  const auto how = still ? vcd::PbcEngine::ItemEnd::Still : vcd::PbcEngine::ItemEnd::Played;
  if (itemBroken_ && *itemBroken_) {
    itemFailed(how);  // that wasn't the end of it
  } else {
    itemOver(how);
  }
}

void DiscSession::itemOver(vcd::PbcEngine::ItemEnd how) {
  const int64_t entryId = currentEntryId_;
  if (how != vcd::PbcEngine::ItemEnd::Unplayable) places_.onOver();
  pbc_->onEof(how);
  const bool loadedAnother = currentEntryId_ >= 0 && currentEntryId_ != entryId;
  if (how != vcd::PbcEngine::ItemEnd::Unplayable || loadedAnother) return;
  if (pbc_->hasItem() || isIdle()) emit itemUnreadable();
}

void DiscSession::itemFailed(vcd::PbcEngine::ItemEnd how) {
  places_.onFailed();
  heldEnd_ = how;
  checkDisc();
}

void DiscSession::onMpvFileLoaded(qint64 playlistEntryId) {
  if (playlistEntryId != currentEntryId_) return;  // see onMpvEndFile()
  failures_ = {};
  places_.onOpened();
}

void DiscSession::onUserActed() {
  failures_ = {};
  places_.onUserActed();
}

void DiscSession::onMpvEndFile(int reason, qint64 playlistEntryId) {
  // An item mpv can't open or demux (unreadable stream, the .bin's drive
  // gone) ends with an error and never sets eof-reached: move on past it,
  // as a hardware player skips an unreadable item, instead of leaving PBC
  // stuck on a black screen.
  if (reason != MPV_END_FILE_REASON_ERROR || !pbc_) return;
  // mpv's events reach us queued: by now the engine may have loaded the
  // next item already (a timeout or a key press), and an earlier item's
  // failure must not skip that one.
  if (playlistEntryId != currentEntryId_) return;
  constexpr int kMaxFailedItemsInARow = 16;
  if (++failures_.inARow > kMaxFailedItemsInARow) {
    // Nothing but failures, going round and round: enough of that. Unless
    // there's a menu among them, which can come round as often as it likes:
    // it's there to choose from, with or without its picture.
    if (!failures_.menuOpen && !pbc_->canChoose()) {
      giveUp();
      return;
    }
    failures_ = {};
  }
  if (failures_.inARow == 1) {
    itemFailed(vcd::PbcEngine::ItemEnd::Unplayable);
  } else {
    // The disc was there a moment ago, so there's no waiting for it.
    places_.onFailed();
    checkDisc();
    itemOver(vcd::PbcEngine::ItemEnd::Unplayable);
  }
}

void DiscSession::checkDisc(bool toStart) {
  if (!disc_) return;
  if (discCheck_) {
    if (!toStart || discCheck_->toStart) return;
    discCheck_->toStart = true;
    emit lookingForDiscChanged();
    return;
  }
  const auto check = std::make_shared<DiscCheck>();
  check->toStart = toStart;
  discCheck_ = check;
  if (toStart) emit lookingForDiscChanged();
  runInBackground(
      [check, toStart, disc = *disc_]() {
        vcd::DrivePatience patience(std::chrono::seconds(10));  // a read error may be a passing one
        // Some answers in turn could go on for ever.
        constexpr int kMaxSearchMs = 30000;
        QElapsedTimer elapsed;
        elapsed.start();
        while (!check->dropped && !elapsed.hasExpired(kMaxSearchMs)) {
          auto why = vcd::DiscError::Code::NoDisc;
          try {
            check->answer = vcd::lookForDisc(disc);
            if (check->answer != vcd::DiscPresence::Gone) return;
          } catch (const vcd::DiscError& e) {
            check->answer.reset();
            why = e.code();
          }
          if (!patience.has(why)) return;
          // openDrive(), which comes next then, waits for one to be put in.
          if (toStart && check->answer == vcd::DiscPresence::Gone) return;
          std::this_thread::sleep_for(vcd::DrivePatience::kPause);
        }
      },
      [this, check]() {
        if (check->dropped) return;
        discCheck_.reset();
        if (check->toStart) emit lookingForDiscChanged();
        onDiscChecked(*check);
      });
}

void DiscSession::dropDiscCheck() {
  const bool wasLooking = isLookingForDisc();
  if (discCheck_) discCheck_->dropped = true;
  discCheck_.reset();
  if (wasLooking) emit lookingForDiscChanged();
}

void DiscSession::onDiscChecked(const DiscCheck& check) {
  using vcd::DiscPresence;
  const std::optional<vcd::PbcEngine::ItemEnd> held = std::exchange(heldEnd_, std::nullopt);
  if (check.answer == DiscPresence::Same) {
    if (check.toStart) emit startRequested();
    if (held) itemOver(*held);
  } else if (check.toStart || check.answer == DiscPresence::Another) {
    stopUnasked();
    if (!driveOpenCancelled_) emit discChanged();  // or else it's being opened already
  } else if (check.answer == DiscPresence::Gone || held || failures_.inARow > 0) {
    // Or there's no telling, but it's not as if it could be played.
    giveUp();
  }
}

void DiscSession::stopUnasked() {
  places_.onCutShort();
  failures_ = {};
  pbc_->onRemoteButton(vcd::RemoteButton::Stop);
}

void DiscSession::giveUp() {
  stopUnasked();
  emit itemUnreadable();
}
