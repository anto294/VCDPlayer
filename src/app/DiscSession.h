#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariant>
#include <functional>
#include <memory>
#include <optional>

#include "../core/DiscError.h"
#include "../core/DiscLoader.h"
#include "../core/PbcEngine.h"
#include "../mpv/VcdStreamProtocol.h"

class MpvPlayer;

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

  // Opens a VCD disc from its .cue, ready for start() or resume(). On error
  // returns false and fills errorMessage (if not nullptr) with a
  // human-readable message.
  bool openDiscPath(const QString& cuePath, QString* errorMessage);
  // Starts the open disc from the beginning (its PBC entry point).
  void start();

  void sendRemoteButton(vcd::RemoteButton btn, int number = 0);
  bool hasDisc() const { return pbc_ != nullptr; }
  // Stopped or at the end of the disc: Play restarts it rather than resuming.
  bool isIdle() const;

  // The open disc's parsed structure (nullptr if none): for the chapter
  // list and the Disc information dialog.
  const vcd::LoadedDisc* disc() const { return disc_ ? &*disc_ : nullptr; }
  QString cuePath() const { return cuePath_; }
  // Plays from ENTRIES.VCD entry `index` (see PbcEngine::jumpToEntry()).
  void jumpToChapter(int index);
  // Resume support (see PbcEngine::ResumePoint): the point is saved along
  // with mpv's time-pos, and handed back to resume() on a later open.
  std::optional<vcd::PbcEngine::ResumePoint> resumePoint() const;
  bool resume(const vcd::PbcEngine::ResumePoint& point, double startSeconds);

 signals:
  void discLoaded(QString volumeId, bool pbcEnabled, int chapters);
  // kind: vcd::PbcEngine::State::Kind converted to int (Loading=0, Playing=1, Menu=2, End=3, Stopped=4).
  // firstChoice: number of the first menu choice (choices are numbered
  // firstChoice .. firstChoice + choiceCount - 1).
  void stateChanged(int kind, int choiceCount, int firstChoice);

 private:
  // vcd::IPlaybackSink
  void loadAndPlay(int64_t lba, int64_t sectorCount, double startSeconds) override;
  void play() override;
  void pause() override;
  void stop() override;

  // vcd::ITimerHost
  void scheduleTimeout(vcd::TimerId id, int64_t ms, std::function<void()> cb) override;
  void cancelTimeout(vcd::TimerId id) override;
  void cancelAllTimeouts();

  void onMpvPropertyChanged(const QString& name, const QVariant& value);
  void onMpvEndFile(int reason, qint64 playlistEntryId);

  // Translated, user-facing sentence for a disc-loading failure kind.
  static QString describe(vcd::DiscError::Code code);

  MpvPlayer* player_;
  vcd::VcdStreamRegistry registry_;
  std::unique_ptr<vcd::PbcEngine> pbc_;
  std::optional<vcd::LoadedDisc> disc_;
  QString cuePath_;
  struct PendingTimer {
    QTimer* timer = nullptr;
    std::function<void()> cb;
  };
  PendingTimer& timerFor(vcd::TimerId id);
  PendingTimer navigationTimer_;
  PendingTimer digitEntryTimer_;

  // mpv's playlist entry for the item loaded last (see onMpvEndFile()).
  int64_t currentEntryId_ = -1;
  // Items in a row that mpv failed to open or play (see onMpvEndFile()).
  int failedItemsInARow_ = 0;
};
