#include "DiscSession.h"

#include <stdexcept>

#include "../core/DiscError.h"
#include "../mpv/MpvPlayer.h"

DiscSession::DiscSession(MpvPlayer* player, QObject* parent) : QObject(parent), player_(player) {
  registry_.installOn(player_->handle());

  for (PendingTimer* t : {&navigationTimer_, &digitEntryTimer_}) {
    t->timer = new QTimer(this);
    t->timer->setSingleShot(true);
    connect(t->timer, &QTimer::timeout, this, [t]() {
      if (!t->cb) return;
      const std::function<void()> cb = std::move(t->cb);
      t->cb = nullptr;
      cb();
    });
  }

  connect(player_, &MpvPlayer::propertyChanged, this, &DiscSession::onMpvPropertyChanged);
  connect(player_, &MpvPlayer::endFile, this, &DiscSession::onMpvEndFile);
  connect(player_, &MpvPlayer::fileLoaded, this, [this]() { failedItemsInARow_ = 0; });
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
  }
  return {};
}

bool DiscSession::openDiscPath(const QString& cuePath, QString* errorMessage) {
  vcd::LoadedDisc loaded;
  try {
    loaded = vcd::loadDisc(cuePath.toStdString());
  } catch (const vcd::DiscError& e) {
    if (errorMessage) {
      *errorMessage = tr("%1\n\nDetails: %2").arg(describe(e.code()), QString::fromStdString(e.detail()));
    }
    return false;
  } catch (const std::exception& e) {
    if (errorMessage) *errorMessage = QString::fromUtf8(e.what());
    return false;
  }

  cancelAllTimeouts();
  // The new engine knows nothing of what the old one loaded, so it could
  // not stop it (e.g. a disc that ends at once, or during the resume
  // prompt): stop the old disc's item here. A late error from it must not
  // count against the new disc either.
  if (pbc_) stop();
  currentEntryId_ = -1;
  pbc_.reset();
  failedItemsInARow_ = 0;
  disc_ = std::move(loaded);
  cuePath_ = cuePath;

  pbc_ = std::make_unique<vcd::PbcEngine>(disc_->info, disc_->entriesFile, disc_->lot, disc_->psd, disc_->trackStreams,
                                          disc_->segmentStreams, this, this);
  pbc_->onStateChanged = [this](const vcd::PbcEngine::State& s) {
    emit stateChanged(static_cast<int>(s.kind), s.choiceCount, s.firstChoice);
  };

  emit discLoaded(QString::fromStdString(disc_->volumeId), disc_->info.pbcEnabled,
                  static_cast<int>(disc_->entriesFile.entries.size()));
  return true;
}

void DiscSession::start() {
  failedItemsInARow_ = 0;
  if (pbc_) pbc_->start();
}

bool DiscSession::isIdle() const {
  if (!pbc_) return true;
  const auto kind = pbc_->state().kind;
  return kind == vcd::PbcEngine::State::Kind::Stopped || kind == vcd::PbcEngine::State::Kind::End;
}

void DiscSession::sendRemoteButton(vcd::RemoteButton btn, int number) {
  failedItemsInARow_ = 0;
  if (pbc_) pbc_->onRemoteButton(btn, number);
}

void DiscSession::jumpToChapter(int index) {
  failedItemsInARow_ = 0;
  if (pbc_) pbc_->jumpToEntry(index);
}

std::optional<vcd::PbcEngine::ResumePoint> DiscSession::resumePoint() const {
  return pbc_ ? pbc_->resumePoint() : std::nullopt;
}

bool DiscSession::resume(const vcd::PbcEngine::ResumePoint& point, double startSeconds) {
  failedItemsInARow_ = 0;
  return pbc_ && pbc_->resume(point, startSeconds);
}

void DiscSession::loadAndPlay(int64_t lba, int64_t sectorCount, double startSeconds) {
  if (!disc_) return;
  const std::string uri = registry_.registerStream(disc_->image, lba, sectorCount);
  // mpv reads "start" when the file loads, so it must be (re)set for every
  // load: a resume position must not stick to the items after it.
  player_->setPropertyString("start",
                             startSeconds > 0 ? QString::number(startSeconds, 'f', 3) : QStringLiteral("none"));
  currentEntryId_ = player_->loadFile(QString::fromStdString(uri));
}

void DiscSession::play() { player_->setPropertyFlag("pause", false); }

void DiscSession::pause() { player_->setPropertyFlag("pause", true); }

// Unloads the item; that never sets eof-reached, so it isn't mistaken for
// the item finishing.
void DiscSession::stop() { player_->command({"stop"}); }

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
  // An item playing to its end: eof-reached, not end-file, because of
  // keep-open=yes (see MpvPlayer's constructor). It goes back to false
  // when the next item loads, so each item reports its end once.
  if (name == QStringLiteral("eof-reached") && value.toBool() && pbc_) pbc_->onEof();
}

void DiscSession::onMpvEndFile(int reason, qint64 playlistEntryId) {
  // An item mpv can't open or demux (unreadable stream, the .bin's drive
  // gone) ends with an error and never sets eof-reached: move on past it,
  // as a hardware player skips an unreadable item, instead of leaving PBC
  // stuck on a black screen. If the items keep failing (a whole menu loop
  // of them, or every item once the image is unreachable), give up rather
  // than spin through them for ever. The count only covers these automatic
  // skips: anything the user does starts it over (start(), remote keys,
  // chapters, resume).
  constexpr int kMaxFailedItemsInARow = 16;
  if (reason != MPV_END_FILE_REASON_ERROR || !pbc_) return;
  // mpv's events reach us queued: by now the engine may have loaded the
  // next item already (a timeout or a key press), and an earlier item's
  // failure must not skip that one.
  if (playlistEntryId != currentEntryId_) return;
  if (++failedItemsInARow_ > kMaxFailedItemsInARow) return;
  pbc_->onEof();
}
