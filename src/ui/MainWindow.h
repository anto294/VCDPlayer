#pragma once

#include <QList>
#include <QMainWindow>

#include "../core/PbcEngine.h"

class QAction;
class QCloseEvent;
class QEvent;
class QDragEnterEvent;
class QDropEvent;
class QKeyEvent;
class QLabel;
class QMenu;
class QPushButton;
class QResizeEvent;
class QScrollArea;
class QSlider;
class QTranslator;

class DiscSession;
class SleepInhibitor;
class Mpris;
class MpvPlayer;
class RemotePanel;
class VideoWidget;

// Main window: menu bar, video area + progress bar, collapsible remote
// panel, VLC-style context menu, drag&drop of .cue files. Pure
// orchestration: the real logic lives in MpvPlayer (rendering/mpv
// commands) and DiscSession (disc parsing + PBC state machine).
class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  explicit MainWindow(QWidget* parent = nullptr);

  // Opens a disc given a .cue path passed from the command line (drag&drop
  // onto the .exe, "open with", manual launch). Must be called after show(),
  // not from the constructor, so any error shows up in a QMessageBox on top
  // of an already-visible window.
  void openDiscPath(const QString& cuePath);

 protected:
  bool event(QEvent* event) override;
  void changeEvent(QEvent* event) override;
  void closeEvent(QCloseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void contextMenuEvent(QContextMenuEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;

 private:
  enum class ZoomDirection { In, Out, Reset };

  void buildMenuBar();
  // Menu bar background/text from the application palette (see the .cpp).
  void applyMenuBarColors();
  void buildFileMenu();
  void buildPlaybackMenu();
  void buildAudioMenu();
  void buildViewMenu();
  void buildLanguageMenu();
  void buildAdvancedMenu();
  void buildExperimentalMenu();
  void buildInfoMenu();
  QMenu* buildContextMenu();
  void showContextMenuAt(const QPoint& globalPos);

  void openDiscDialog();
  // "Open from drive": a submenu of parent listing the CD/DVD drives,
  // filled each time it opens (drives come and go: USB).
  void addDriveMenu(QMenu* parent);
  // Opens the disc in a drive; DiscSession reads it in the background and
  // onDriveOpenFinished() takes it from there.
  void openDrive(const QString& device);
  void readDrive(const QString& device);
  void onDriveOpenFinished(bool ok, const QString& errorMessage);
  // The remote panel's title and status line, from the disc's last state.
  void showDiscStatus();
  // What a resume point of the open disc is saved under: the .cue's path,
  // or for a disc in a drive (whichever drive, and it can be swapped for
  // another) its volume name and size.
  QString resumeKey() const;
  // File > Recent discs: the last kMaxRecentDiscs .cue files opened
  // successfully, most recent first ("recentDiscs" setting).
  void addRecentDisc(const QString& cuePath);
  void fillRecentDiscsMenu(QMenu* menu);
  // Resume support: the open disc's playback position is saved (or
  // forgotten, when not in the middle of a video) when it's closed, and
  // offered back the next time it's opened. See saveResumePoint().
  // unasked: it isn't the user who's leaving it, the disc has to be stopped.
  void saveResumePoint(bool unasked = false);
  // "Go to chapter": one entry per ENTRIES.VCD entry of the open disc.
  void fillChapterMenu(QMenu* menu);
  bool offerResume(const QString& path);  // path: a resumeKey()
  // Play, with the disc stopped or at its end.
  void startOver();
  void sendRemoteButton(vcd::RemoteButton btn, int number = 0);
  // Space bar: Play if paused/stopped/ended, Pause if playing.
  void togglePlayPause();

  void applyZoom(ZoomDirection direction);
  void toggleFullscreen();
  // What's shown in full screen, or in a window.
  void layOutForFullscreen(bool fullscreen);
  void toggleAlwaysOnTop();
  void toggleMute();
  // Karaoke discs put the vocals on one channel and the backing track on
  // the other: "stereo", "left" or "right" (that channel on both
  // speakers). Lasts for the session, not saved: a disc opened next time
  // shouldn't silently start without its vocals.
  void setAudioChannels(const QString& mode);
  void addAudioChannelActions(QMenu* menu);
  void toggleRemotePanel();
  void setShowProgressBar(bool show);
  void setShowTimeLabel(bool show);
  void takeScreenshot();
  // In the status bar, which is only there while it has something to say.
  void showBriefly(const QString& message);
  void showAboutDialog();
  void showDiscInfoDialog();

  // "auto"/"software"/"hardware", persisted and applied on next launch —
  // switching the render backend live mid-session isn't worth the risk
  // (see MpvPlayer::initRenderContext()), so this just saves the choice and
  // tells the user to restart.
  void setRenderBackendSetting(const QString& value);

  // Unlike the render backend itself, this applies immediately — it's just
  // an mpv option (glsl-shaders), not something that needs the render
  // context rebuilt — but only has any visible effect while the Hardware
  // (OpenGL) backend is active, since it hooks into mpv's GPU shader
  // pipeline (see shaders/README.md and MpvPlayer::initRenderContext()).
  // id: one of the GPU upscaling presets (UpscalerPresets() in the .cpp).
  void setUpscaler(const QString& id);

  // Also applies immediately. mpv's software renderer already scales with
  // Lanczos + full chroma interpolation by default (about as good as
  // libswscale itself gets); this layers a sharpening pass on top (sws-ls/
  // sws-cs), which is what actually helps a source stretched by as large a
  // factor as VCD's 352x288 usually is. Only affects the Software backend.
  void setCpuUpscalingEnabled(bool enabled);

  // Switches the active UI language ("en"/"it"), persists the choice, and
  // rebuilds every translatable widget in place — no restart required.
  void setLanguage(const QString& languageCode);
  // Installs the translations for currentLanguage_ in place of any others.
  void loadTranslations();
  void retranslateUi();

  void applyViewSettingsToUi();
  void setRemoteVisible(bool visible);
  void updateOverlayPositions();
  void updateWindowTitle();
  // Keeps the screen on while the disc plays, or is about to go on.
  void updateSleepInhibitor();
  // Size, position and maximized state, for the next launch. In full screen
  // the ones from before it, saved on the way in, stay.
  void saveWindowGeometry();
  void onMpvPropertyChanged(const QString& name, const QVariant& value);
  void setupMpris();
  // Pushes playback status / disc / volume to MPRIS (no-op without it).
  void updateMpris();

  MpvPlayer* player_;
  DiscSession* session_;
  SleepInhibitor* sleepInhibitor_;
  Mpris* mpris_ = nullptr;  // Linux/BSD only (VCDPLAYER_HAVE_MPRIS)
  // Last DiscSession::stateChanged(), Loading (0) from a disc's opening to
  // its start; -1 = no disc.
  int discState_ = -1;
  int choiceCount_ = 0;
  int firstChoice_ = 1;
  bool discHasPbc_ = false;
  bool itemUnreadable_ = false;  // see DiscSession::itemUnreadable()
  // The disc was stopped unasked (DiscSession::aboutToStop()), in the middle
  // of something: the resume point saved then is good until it plays again.
  bool cutShort_ = false;
  bool askingToResume_ = false;  // offerResume()'s question is on screen
  bool playerIdle_ = true;       // mpv's core-idle
  VideoWidget* video_;
  RemotePanel* remote_;
  QScrollArea* remoteScroll_;  // holds remote_, so its height never sets the window's minimum
  QWidget* toggleRailSpacer_;  // slot for panelToggleButton_ between video and panel; hidden when panel is collapsed so
                               // the video reclaims that width
  QWidget* progressRow_;
  QSlider* seekBar_;
  QLabel* timeCurrentLabel_;
  QLabel* timeDurationLabel_;
  QPushButton* panelToggleButton_;

  QAction* fullscreenAction_ = nullptr;
  QAction* alwaysOnTopAction_ = nullptr;
  QAction* muteAction_ = nullptr;
  QAction* showProgressBarAction_ = nullptr;
  QAction* showTimeLabelAction_ = nullptr;
  QAction* showRemoteAction_ = nullptr;
  QAction* cpuUpscalingAction_ = nullptr;
  QMenu* audioChannelsMenu_ = nullptr;  // in the menu bar, kept in sync by setAudioChannels()

  bool showRemote_ = true;
  bool showProgressBarSetting_ = true;
  bool showTimeLabelSetting_ = true;

  QString currentDiscTitle_;
  QString currentDiscName_;  // the .cue's file name, or the disc's name and drive: for the window title
  double lastDuration_ = 0.0;
  bool seekDragging_ = false;
  bool laidOutForFullscreen_ = false;

  QString currentLanguage_ = QStringLiteral("en");
  QList<QTranslator*> translators_;  // installed, for currentLanguage_

  QString renderBackendSetting_ = QStringLiteral("auto");
  QString upscaler_ = QStringLiteral("off");  // GPU upscaling preset id (see UpscalerPresets())
  bool cpuUpscalingEnabled_ = false;
  QString audioChannels_ = QStringLiteral("stereo");
};
