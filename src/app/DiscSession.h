#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "../core/DiscError.h"
#include "../core/DiscLoader.h"
#include "../core/PbcEngine.h"
#ifdef VCDPLAYER_HAVE_CD_DRIVES
#include "../drive/CdDrive.h"
#endif
#include "../mpv/VcdStreamProtocol.h"

class MpvPlayer;
class QThread;

// Wires together DiscLoader (disc parsing), VcdStreamRegistry (vcdxa://
// streaming), and PbcEngine (PBC state machine), acting as PbcEngine's
// IPlaybackSink/ITimerHost via Qt (QTimer for Selection node timeouts, mpv
// for actual playback). A single instance lives for the whole app
// session; each disc open replaces the PbcEngine but reuses the same
// MpvPlayer and the same VcdStreamRegistry.
class DiscSession : public QObject, public vcd::IPlaybackSink, public vcd::ITimerHost {
  Q_OBJECT

 public:
  explicit DiscSession(MpvPlayer* player, QObject* parent = nullptr);
  ~DiscSession() override;

  // Opens a VCD disc from its .cue, ready for start() or resume(). On error
  // returns false and fills errorMessage (if not nullptr) with a
  // human-readable message. Supersedes an openDrive() still in progress.
  bool openDiscPath(const QString& cuePath, QString* errorMessage);
#ifdef VCDPLAYER_HAVE_CD_DRIVES
  // Looks for the computer's CD/DVD drives and hands them to `found`: before
  // returning if they answer at once, as they normally do; later, when one
  // is busy (with a scratch, say).
  using DrivesFound = std::function<void(const std::vector<vcd::DriveInfo>&)>;
  void findDrives(DrivesFound found);
  // Opens the Video CD in a drive. Reading it takes seconds (spin-up,
  // seeks), so that happens on a thread of its own; driveOpenFinished()
  // follows, once per call. A later open, from a drive or a .cue,
  // supersedes this one.
  void openDrive(const QString& device);
#endif
  // Starts the open disc from the beginning (its PBC entry point).
  void start();

  void sendRemoteButton(vcd::RemoteButton btn, int number = 0);
  bool hasDisc() const { return pbc_ != nullptr; }
  // Stopped or at the end of the disc: Play restarts it rather than resuming.
  bool isIdle() const;
  // Nothing plays, but the disc is about to go on (PbcEngine::isWaiting()).
  bool isWaiting() const { return pbc_ && pbc_->isWaiting(); }
  // Play was pressed with the disc stopped or at its end: it starts over once
  // it's clear that it's still the one in the drive.
  bool isLookingForDisc() const { return discCheck_ && discCheck_->toStart; }

  // The open disc's parsed structure (nullptr if none): for the chapter
  // list and the Disc information dialog.
  const vcd::LoadedDisc* disc() const { return disc_ ? &*disc_ : nullptr; }
  // Where the open disc comes from: its .cue, or its drive's device.
  QString source() const { return source_; }
  bool isFromDrive() const { return fromDrive_; }
  // Plays from ENTRIES.VCD entry `index` (see PbcEngine::jumpToEntry()).
  void jumpToChapter(int index);
  // Resume support (see PbcEngine::ResumePoint): the point is saved along
  // with mpv's time-pos, and handed back to resume() on a later open.
  // After items that can't be read, it's the first of them.
  std::optional<vcd::PbcEngine::ResumePoint> resumePoint() const;
  // Where that item was to start, for one that mpv hasn't opened yet, or
  // couldn't.
  double itemStart() const { return failures_.inARow > 0 ? failures_.firstStart : itemStart_; }
  bool resume(const vcd::PbcEngine::ResumePoint& point, double startSeconds);

 signals:
  void discLoaded(QString volumeId, bool pbcEnabled);
  // kind: vcd::PbcEngine::State::Kind converted to int (Loading=0, Playing=1, Menu=2, End=3, Stopped=4).
  // firstChoice: number of the first menu choice (choices are numbered
  // firstChoice .. firstChoice + choiceCount - 1).
  void stateChanged(int kind, int choiceCount, int firstChoice);
  // The end of an openDrive(): ok, or a human-readable errorMessage. Both
  // false and empty if a later open superseded it.
  void driveOpenFinished(bool ok, QString errorMessage);
  // isWaiting() may have changed.
  void waitingChanged();
  // Play was pressed with the disc stopped or at its end, and it's there:
  // it's to be started, with start() or resume().
  void startRequested();
  // The disc is about to be stopped, but not because the user said so: it
  // can't be read any more, or isn't there. The last moment to see where it
  // has got to.
  void aboutToStop();
  // There's another disc in the drive that the open one came from, to be
  // opened in its place. (Or none, if it was about to be started over: that
  // tells the user.) The open one has been stopped.
  void discChanged();
  // isLookingForDisc() has changed.
  void lookingForDiscChanged();
  // The current item can't be read, and there's nothing else to go on to: a
  // menu is left without its picture, or the disc is over. Or no item can,
  // one after the other, and playback has been stopped.
  void itemUnreadable();

 private:
  // vcd::IPlaybackSink
  void loadAndPlay(int64_t lba, int64_t sectorCount, double startSeconds) override;
  void play() override;
  void pause() override;
  void stop() override;
  bool showsStill() const override;

  // vcd::ITimerHost
  void scheduleTimeout(vcd::TimerId id, int64_t ms, std::function<void()> cb) override;
  void cancelTimeout(vcd::TimerId id) override;
  void cancelAllTimeouts();

  void onMpvPropertyChanged(const QString& name, const QVariant& value);
  void onMpvEndFile(int reason, qint64 playlistEntryId);

  // Stops an openDrive() still in progress, which finishes as superseded.
  void cancelDriveOpen();
  // Runs `work` on a thread of its own and then `done` on this one, unless
  // the session is gone by then.
  QThread* runInBackground(std::function<void()> work, std::function<void()> done);

  // Makes a freshly loaded disc the open one, ready for start().
  void adopt(vcd::LoadedDisc loaded, const QString& source, bool fromDrive);

  // Translated, user-facing sentence for a disc-loading failure kind.
  static QString describe(vcd::DiscError::Code code);
  // That sentence and the error's untranslated details under it.
  static QString errorText(const vcd::DiscError& e);

  MpvPlayer* player_;
  vcd::VcdStreamRegistry registry_;
  std::unique_ptr<vcd::PbcEngine> pbc_;
  std::optional<vcd::LoadedDisc> disc_;
  QString source_;
  bool fromDrive_ = false;
  std::shared_ptr<std::atomic<bool>> driveOpenCancelled_;  // of the openDrive() in progress, if any
  QList<QThread*> background_;                             // see runInBackground()
#ifdef VCDPLAYER_HAVE_CD_DRIVES
  std::vector<DrivesFound> awaitingDrives_;  // findDrives() calls not answered yet
#endif
  struct PendingTimer {
    QTimer* timer = nullptr;
    std::function<void()> cb;
  };
  PendingTimer& timerFor(vcd::TimerId id);
  PendingTimer navigationTimer_;
  PendingTimer digitEntryTimer_;

  // mpv's playlist entry for the item loaded last, -1 once it's stopped (see
  // onMpvEndFile()).
  int64_t currentEntryId_ = -1;
  std::shared_ptr<const std::atomic<bool>> itemBroken_;  // VcdStreamRegistry::Stream::broken of that item
  double itemStart_ = 0;

  // The current item is over: the disc goes on from there.
  void itemOver(vcd::PbcEngine::ItemEnd how);
  // The same for one that couldn't be read, or not to its end: only once it's
  // clear that the disc is still there. If it isn't, it's this item that it
  // was at.
  void itemFailed(vcd::PbcEngine::ItemEnd how);
  std::optional<vcd::PbcEngine::ItemEnd> heldEnd_;  // until then

  // Items that mpv failed to open or play (see onMpvEndFile()), since one
  // that it did, or the user doing something.
  struct Failures {
    int inARow = 0;
    std::optional<vcd::PbcEngine::ResumePoint> firstOne;  // see resumePoint() and itemStart()
    double firstStart = 0;
    bool menuOpen = false;  // there was a menu to choose from in the meantime
  };
  Failures failures_;
  void resetFailures() { failures_ = {}; }

  // Looks for the disc, and stops playback if it's gone, or sees to it that
  // another one in its place is opened. Or, toStart: has the disc started if
  // it's there. Answers later: a drive may take seconds to say so.
  void checkDisc(bool toStart = false);
  struct DiscCheck {
    std::optional<vcd::DiscPresence> answer;  // none: there's no telling
    bool toStart = false;                     // see isLookingForDisc()
    std::atomic<bool> dropped{false};         // it's of no use any more
  };
  std::shared_ptr<DiscCheck> discCheck_;  // the one going on, if any
  void onDiscChecked(const DiscCheck& check);
  void dropDiscCheck();
  // Whether a disc in a drive hasn't played for long enough to be changed.
  bool hasRested() const;
  QElapsedTimer idleSince_;  // since when nothing plays, if so
  // Stops, as if Stop had been pressed: Play starts the disc over.
  void stopUnasked();
  // The same, saying that the disc can't be read.
  void giveUp();
};
