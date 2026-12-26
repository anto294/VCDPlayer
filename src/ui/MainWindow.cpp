#include "MainWindow.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLibraryInfo>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTranslator>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "../app/DiscSession.h"
#include "../app/SleepInhibitor.h"
#ifdef VCDPLAYER_HAVE_MPRIS
#include "../app/Mpris.h"
#endif
#include "../mpv/MpvPlayer.h"
#include "RemotePanel.h"
#include "VideoWidget.h"

namespace {

constexpr int kSeekBarMax = 1000;
constexpr int kWindowMargin = 24;
constexpr int kLayoutSpacing = 10;
constexpr int kPanelWidth = 224;      // remote panel column (its scroll area's fixed width)
constexpr int kToggleRailWidth = 36;  // permanent slot for panelToggleButton_, see updateOverlayPositions()
constexpr int kMaxRecentDiscs = 10;
constexpr int kMaxResumePoints = 20;
constexpr const char* kRepeats = "repeats";  // on a QAction whose shortcut can be held down
// Only worth resuming: a real video (not a still or a short clip), not
// just started and not about to end.
constexpr double kResumeMinDuration = 120;
constexpr double kResumeMargin = 30;

// mpv's software renderer defaults to zimg for the actual scale step
// (sws-allow-zimg=yes by default) when it's compiled in, as it is here —
// and zimg has no equivalent to libswscale's sharpen params, so sws-ls/
// sws-cs below are silently ignored as long as zimg is the one doing the
// work (found by reading video/sws_utils.c's allow_zimg()/mp_sws_reinit()
// after the toggle visibly did nothing). Turning zimg off for these two
// options to have any effect at all is a real quality trade-off — zimg is
// generally the nicer scaler — but that's the whole point of this being an
// explicit, opt-in "sharpen mode" rather than always-on.
// The sharpen values themselves counter the softness a large upscale
// factor (VCD's 352x288 source, stretched to whatever the window ends up)
// tends to leave behind; luma sharpened more than chroma is the usual
// balance, since sharpening chroma harder introduces color fringing before
// it looks any crisper. What libswscale does with them is subtract that much
// of a blurred copy of the picture: with no blur (sws-lgb/sws-cgb, in source
// pixels) that's the picture itself, and nothing changes at all.
constexpr double kCpuUpscaleLumaSharpen = 0.5;
constexpr double kCpuUpscaleChromaSharpen = 0.3;
constexpr double kCpuUpscaleBlur = 1.0;

void applyCpuUpscaling(MpvPlayer* player, bool enabled) {
  player->setPropertyFlag("sws-allow-zimg", !enabled);
  player->setPropertyDouble("sws-lgb", enabled ? kCpuUpscaleBlur : 0.0);
  player->setPropertyDouble("sws-cgb", enabled ? kCpuUpscaleBlur : 0.0);
  player->setPropertyDouble("sws-ls", enabled ? kCpuUpscaleLumaSharpen : 0.0);
  player->setPropertyDouble("sws-cs", enabled ? kCpuUpscaleChromaSharpen : 0.0);
}

// The buttons of message boxes come with Qt's texts, translated only where
// Qt's own translations are around (or the desktop has its own). They're in
// ours as well, under Qt's names for them.
[[maybe_unused]] const char* const kQtButtons[] = {
    QT_TRANSLATE_NOOP("QPlatformTheme", "OK"),
    QT_TRANSLATE_NOOP("QPlatformTheme", "&Yes"),
    QT_TRANSLATE_NOOP("QPlatformTheme", "&No"),
    QT_TRANSLATE_NOOP("QGnomeTheme", "&OK"),
};

QString formatTime(double seconds) {
  const int s = static_cast<int>(std::max(0.0, std::floor(seconds)));
  return QStringLiteral("%1:%2").arg(s / 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
}

// GPU upscaling presets for Experimental > GPU upscaling: each is a chain
// of mpv user shaders from shaders/ (sources, versions and licenses in
// shaders/README.md). They only take effect with the Hardware (OpenGL)
// render backend, which runs mpv's GPU shader pipeline. Only shaders that
// work with the classic "gpu" renderer behind libmpv's render API qualify:
// ArtCNN (crashes it with an assertion) and NVIDIA Image Scaling (uses
// //!PARAM, which only gpu-next parses) were tried and left out.
struct UpscalerPreset {
  const char* id;     // persisted in the "upscaler" setting
  const char* label;  // menu text, translated in buildExperimentalMenu()
  QStringList files;  // shader chain, applied in this order
};

const std::vector<UpscalerPreset>& UpscalerPresets() {
  static const std::vector<UpscalerPreset> kPresets = {
      {"off", QT_TRANSLATE_NOOP("MainWindow", "Off"), {}},
      {"anime4k",
       QT_TRANSLATE_NOOP("MainWindow", "Anime4K — cartoons (restore + upscale)"),
       {QStringLiteral("Anime4K_Clamp_Highlights.glsl"), QStringLiteral("Anime4K_Restore_CNN_M.glsl"),
        QStringLiteral("Anime4K_Upscale_CNN_x2_M.glsl")}},
      {"fsrcnnx",
       QT_TRANSLATE_NOOP("MainWindow", "FSRCNNX — live action"),
       {QStringLiteral("FSRCNNX_x2_8-0-4-1.glsl")}},
      {"ravu", QT_TRANSLATE_NOOP("MainWindow", "RAVU — general purpose"), {QStringLiteral("ravu-lite-ar-r3.hook")}},
      {"fsr", QT_TRANSLATE_NOOP("MainWindow", "AMD FSR — fast"), {QStringLiteral("FSR.glsl")}},
      {"cas", QT_TRANSLATE_NOOP("MainWindow", "AMD CAS — sharpening only"), {QStringLiteral("CAS-scaled.glsl")}},
  };
  return kPresets;
}

// Where the bundled shaders are: next to the executable (build tree,
// portable zip, AppImage), or ../share/vcdplayer/shaders for an installed
// system package (.deb, Flatpak), see the install rules in CMakeLists.txt.
QString ShaderDir() {
  const QString appDir = QCoreApplication::applicationDirPath();
  if (QDir(appDir + QStringLiteral("/shaders")).exists()) return appDir + QStringLiteral("/shaders");
  return QDir::cleanPath(appDir + QStringLiteral("/../share/vcdplayer/shaders"));
}

QString ScreenshotDir() {
  return QStandardPaths::writableLocation(QStandardPaths::PicturesLocation) + QStringLiteral("/VCDPlayer");
}

// mpv's glsl-shaders value for a preset: full paths, joined with the
// platform's path-list separator (':' on Unix, ';' on Windows). Shaders are
// plain files (see ShaderDir()), not Qt resources: mpv reads them by path
// and knows nothing of :/ paths.
QString UpscalerShaderList(const QString& id) {
  QStringList paths;
  for (const UpscalerPreset& p : UpscalerPresets()) {
    if (id != QLatin1String(p.id)) continue;
    for (const QString& f : p.files) paths << ShaderDir() + QLatin1Char('/') + f;
  }
  return paths.join(QDir::listSeparator());
}

// Keeps a single child locked to a 4:3 box, centered within whatever space
// the layout gives this container. video_ used to simply fill its layout
// cell, with mpv pillarboxing/letterboxing the picture *inside* that
// (arbitrarily-shaped) black-bordered rect; wrapping it in this box instead
// moves that shaping to the Qt widget itself, so the visible frame always
// matches the VCD picture's own 4:3 shape rather than floating inside a
// bigger box.
class AspectRatioBox : public QWidget {
 public:
  AspectRatioBox(QWidget* content, QWidget* parent) : QWidget(parent), content_(content) { content_->setParent(this); }

 protected:
  void resizeEvent(QResizeEvent*) override {
    constexpr double kAspect = 4.0 / 3.0;
    int targetW = width();
    int targetH = static_cast<int>(std::round(targetW / kAspect));
    if (targetH > height()) {
      targetH = height();
      targetW = static_cast<int>(std::round(targetH * kAspect));
    }
    content_->setGeometry((width() - targetW) / 2, (height() - targetH) / 2, targetW, targetH);
  }

 private:
  QWidget* content_;
};

// Makes a left click on a QSlider's groove jump the handle straight to the
// clicked spot (and start a drag from there), instead of Qt's default of
// stepping one page towards it: for a seek bar, clicking somewhere means
// "go there". Uses the application style as its base without owning it.
class AbsoluteClickSliderStyle : public QProxyStyle {
 public:
  int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                QStyleHintReturn* returnData) const override {
    if (hint == QStyle::SH_Slider_AbsoluteSetButtons) return Qt::LeftButton;
    return QProxyStyle::styleHint(hint, option, widget, returnData);
  }
};

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
  // Install the saved language's translator before building any widget, so
  // the very first buildMenuBar()/RemotePanel construction below already
  // produces the right-language text instead of flashing English first.
  // First launch: follow the system language when we ship a translation
  // for it (Italian), English otherwise. An explicit choice from the
  // Language menu is saved and wins from then on.
  const QString systemDefault =
      QLocale::system().language() == QLocale::Italian ? QStringLiteral("it") : QStringLiteral("en");
  currentLanguage_ = QSettings().value(QStringLiteral("language"), systemDefault).toString();
  loadTranslations();

  updateWindowTitle();
  // Preferred size (tall enough for the whole remote panel without
  // scrolling), shrunk to fit small screens: a fixed 1155x700 minimum
  // didn't fit e.g. a 1366x768 laptop at 125% scaling (~1093x614 logical
  // pixels). The real minimum now comes from the layout itself (the video
  // box's own minimum; the remote panel scrolls when it doesn't fit).
  QSize initialSize(1155, 760);
  if (const QScreen* screen = QGuiApplication::primaryScreen()) {
    initialSize = initialSize.boundedTo(screen->availableGeometry().size() * 0.9);
  }
  resize(initialSize);
  // Restores the last session's size/position (and maximized state) over
  // the default above; a no-op on first launch.
  restoreGeometry(QSettings().value(QStringLiteral("window/geometry")).toByteArray());
  // Not full screen, though, if that's how it was closed: it takes more than
  // the window's state (toggleFullscreen()), and would be a surprise.
  setWindowState(windowState() & ~Qt::WindowFullScreen);
  setAcceptDrops(true);
  // The keys are the remote control's (keyPressEvent()), so none of the
  // controls takes the focus. The window has to, though: with no focus to go
  // back to, the menu bar keeps it once a menu was opened from the keyboard,
  // and Escape is lost on it, full screen or not.
  setFocusPolicy(Qt::StrongFocus);
  setFocus();

  renderBackendSetting_ = QSettings().value(QStringLiteral("renderBackend"), QStringLiteral("auto")).toString();
  // View toggles persist across launches. Progress bar and time default to
  // on: without them there's no visible position or way to seek at all.
  showRemote_ = QSettings().value(QStringLiteral("view/remotePanel"), true).toBool();
  showProgressBarSetting_ = QSettings().value(QStringLiteral("view/progressBar"), true).toBool();
  showTimeLabelSetting_ = QSettings().value(QStringLiteral("view/timeLabel"), true).toBool();

  player_ = new MpvPlayer(this);
  player_->setPropertyDouble("volume", QSettings().value(QStringLiteral("volume"), 100.0).toDouble());
  // "Automatic" is resolved once here, at startup, rather than re-probed
  // every launch inside MpvPlayer itself — keeps the (GL-context-creating)
  // detection probe next to the rest of the Advanced-settings UI instead of
  // buried in the render backend it's picking between.
  MpvPlayer::RenderBackend backend = MpvPlayer::RenderBackend::Software;
  if (renderBackendSetting_ == QStringLiteral("hardware")) {
    backend = MpvPlayer::RenderBackend::OpenGL;
  } else if (renderBackendSetting_ == QStringLiteral("auto")) {
    backend = MpvPlayer::detectBestRenderBackend();
  }
  player_->setPreferredRenderBackend(backend);

  // Just an mpv option (see setUpscaler()), so it's safe to set
  // straight away regardless of which backend ends up active — it only
  // does anything once the GPU shader pipeline (Hardware/OpenGL backend)
  // is actually in use. Set directly rather than through
  // setUpscaler() so startup doesn't pop the "requires Hardware
  // rendering" notice on every launch when the setting is on but Automatic
  // resolved to Software.
  // "aiUpscaling" was the old on/off Anime4K toggle: carry it over.
  const QString legacyDefault = QSettings().value(QStringLiteral("aiUpscaling"), false).toBool()
                                    ? QStringLiteral("anime4k")
                                    : QStringLiteral("off");
  upscaler_ = QSettings().value(QStringLiteral("upscaler"), legacyDefault).toString();
  if (upscaler_ != QStringLiteral("off")) player_->setPropertyString("glsl-shaders", UpscalerShaderList(upscaler_));

  // Same idea as above, but for the Software backend's sharpen-on-top-of-
  // Lanczos pass (see setCpuUpscalingEnabled()): applied directly here to
  // skip the "wrong backend active" notice on every launch.
  cpuUpscalingEnabled_ = QSettings().value(QStringLiteral("cpuUpscaling"), false).toBool();
  if (cpuUpscalingEnabled_) applyCpuUpscaling(player_, true);

  session_ = new DiscSession(player_, this);
  sleepInhibitor_ = new SleepInhibitor(this);
  setupMpris();

  auto* central = new QWidget(this);
  setCentralWidget(central);
  // Video and panel sit side by side, never overlapping — the video always
  // gets every pixel not spoken for by the panel or its toggle button.
  // toggleRailSpacer_ reserves a slot for panelToggleButton_ between the
  // video and the panel while the panel is open; it's hidden along with the
  // panel when collapsed (see setRemoteVisible()) so the video reclaims that
  // width instead of leaving it as dead space. Window margins are equal on
  // both sides, so with no rail reserved the video area is symmetric on its
  // own — and mpv always centers the actual (4:3) picture within whatever
  // rect video_ ends up with — so the picture stays centered too, without
  // needing a separate balancing widget.
  auto* rootLayout = new QHBoxLayout(central);
  rootLayout->setContentsMargins(kWindowMargin, kWindowMargin, kWindowMargin, kWindowMargin);
  rootLayout->setSpacing(kLayoutSpacing);

  auto* mainArea = new QWidget(central);
  auto* mainAreaLayout = new QVBoxLayout(mainArea);
  mainAreaLayout->setContentsMargins(0, 0, 0, 0);
  mainAreaLayout->setSpacing(10);

  video_ = new VideoWidget(player_);
  video_->setStyleSheet("background: #000; border: 1px solid #2a2d36; border-radius: 4px;");
  auto* videoBox = new AspectRatioBox(video_, mainArea);
  videoBox->setMinimumSize(160, 120);  // 4:3, matches AspectRatioBox's own ratio
  mainAreaLayout->addWidget(videoBox, 1);

  progressRow_ = new QWidget(mainArea);
  auto* progressLayout = new QHBoxLayout(progressRow_);
  progressLayout->setContentsMargins(0, 0, 0, 0);
  progressLayout->setSpacing(10);
  timeCurrentLabel_ = new QLabel(QStringLiteral("00:00"), progressRow_);
  timeCurrentLabel_->setStyleSheet("font-size: 12px;");
  seekBar_ = new QSlider(Qt::Horizontal, progressRow_);
  // No keyboard focus here, on the panel toggle or on the panel's scroll
  // area: the arrow keys belong to the remote control (keyPressEvent()),
  // and a slider or scroll area focused by a click would eat them.
  seekBar_->setFocusPolicy(Qt::NoFocus);
  seekBar_->setRange(0, kSeekBarMax);
  // Click-to-seek: the handle jumps to the click and the existing
  // sliderReleased handler below performs the seek, as after a drag.
  auto* seekBarStyle = new AbsoluteClickSliderStyle;
  seekBarStyle->setParent(seekBar_);
  seekBar_->setStyle(seekBarStyle);
  timeDurationLabel_ = new QLabel(QStringLiteral("00:00"), progressRow_);
  timeDurationLabel_->setStyleSheet("font-size: 12px;");
  progressLayout->addWidget(timeCurrentLabel_);
  progressLayout->addWidget(seekBar_, 1);
  progressLayout->addWidget(timeDurationLabel_);
  mainAreaLayout->addWidget(progressRow_, 0);

  rootLayout->addWidget(mainArea, 1);

  toggleRailSpacer_ = new QWidget(central);
  toggleRailSpacer_->setFixedWidth(kToggleRailWidth);
  toggleRailSpacer_->setAttribute(Qt::WA_TransparentForMouseEvents);
  rootLayout->addWidget(toggleRailSpacer_, 0);

  remote_ = new RemotePanel(central);
  // The panel's full height (~650 px) used to be the window's minimum
  // height, too tall for small or scaled screens. Inside a scroll area it
  // fills the column normally and only scrolls when the window is shorter
  // than it. The column width stays fixed; the panel itself takes whatever
  // the viewport leaves next to a scroll bar.
  remoteScroll_ = new QScrollArea(central);
  remoteScroll_->setWidget(remote_);
  remoteScroll_->setWidgetResizable(true);
  remoteScroll_->setFrameShape(QFrame::NoFrame);
  remoteScroll_->setFocusPolicy(Qt::NoFocus);
  remoteScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  remoteScroll_->setFixedWidth(kPanelWidth);
  rootLayout->addWidget(remoteScroll_, 0);

  panelToggleButton_ = new QPushButton(central);
  panelToggleButton_->setFixedSize(28, 51);
  panelToggleButton_->setFocusPolicy(Qt::NoFocus);
  panelToggleButton_->setCursor(Qt::PointingHandCursor);
  // Floats on top of toggleRailSpacer_'s reserved slot while the panel is
  // open, or hugs the window's right margin once it's collapsed (see
  // updateOverlayPositions()), so it reads as its own control rather than a
  // tab fused flush onto either side.
  panelToggleButton_->setStyleSheet(
      "QPushButton { background: #262932; color: #e8e8ec; border: 1px solid #43485a;"
      "  border-radius: 10px; font-size: 14px; font-weight: 600; padding: 0; }"
      "QPushButton:hover { background: #313543; border-color: #5a6178; }");
  panelToggleButton_->raise();

  buildMenuBar();

  // Left in place, the status bar would keep a strip of the window for
  // itself after its first message, in full screen too.
  statusBar()->setSizeGripEnabled(false);
  statusBar()->hide();
  connect(statusBar(), &QStatusBar::messageChanged, this, [this](const QString& message) {
    if (message.isEmpty()) statusBar()->hide();
  });

  connect(video_, &VideoWidget::doubleClicked, this, &MainWindow::toggleFullscreen);
  connect(video_, &VideoWidget::rightClicked, this, &MainWindow::showContextMenuAt);

  connect(panelToggleButton_, &QPushButton::clicked, this, &MainWindow::toggleRemotePanel);

  connect(remote_, &RemotePanel::openDiscRequested, this, &MainWindow::openDiscDialog);
  connect(remote_, &RemotePanel::remoteButtonPressed, this, [this](vcd::RemoteButton btn) { sendRemoteButton(btn); });
  connect(remote_, &RemotePanel::playPauseToggled, this, &MainWindow::togglePlayPause);
  connect(remote_, &RemotePanel::numberPressed, this,
          [this](int digit) { sendRemoteButton(vcd::RemoteButton::Number, digit); });
  connect(remote_, &RemotePanel::muteToggled, this, &MainWindow::toggleMute);
  connect(remote_, &RemotePanel::volumeChanged, this,
          [this](int value) { player_->setPropertyDouble("volume", value); });
  connect(remote_, &RemotePanel::fullscreenToggled, this, &MainWindow::toggleFullscreen);

  // Holding the handle (or, with click-to-seek, the spot just clicked)
  // must stop time-pos updates from moving it until the release seeks.
  connect(seekBar_, &QSlider::sliderPressed, this, [this]() { seekDragging_ = true; });
  connect(seekBar_, &QSlider::sliderMoved, this, [this](int value) {
    seekDragging_ = true;
    if (lastDuration_ > 0) timeCurrentLabel_->setText(formatTime((value / double(kSeekBarMax)) * lastDuration_));
  });
  connect(seekBar_, &QSlider::sliderReleased, this, [this]() {
    if (lastDuration_ > 0) {
      const double secs = (seekBar_->value() / double(kSeekBarMax)) * lastDuration_;
      player_->command({"seek", QString::number(secs, 'f', 3), "absolute"});
    } else {
      seekBar_->setValue(0);  // there's nothing to go to: it was clicked while stopped
    }
    seekDragging_ = false;
  });

  connect(player_, &MpvPlayer::propertyChanged, this, &MainWindow::onMpvPropertyChanged);
  connect(player_, &MpvPlayer::fileLoaded, this, [this]() {
    if (!itemUnreadable_) return;
    itemUnreadable_ = false;
    showDiscStatus();
  });
  connect(player_, &MpvPlayer::logMessage, this, [](const QString& text) { qWarning().noquote() << text; });

  connect(session_, &DiscSession::discLoaded, this, [this](const QString& volumeId, bool pbcEnabled) {
    currentDiscTitle_ = volumeId.isEmpty() ? tr("Disc") : volumeId;
    discState_ = static_cast<int>(vcd::PbcEngine::State::Kind::Loading);
    discHasPbc_ = pbcEnabled;
    itemUnreadable_ = false;
    cutShort_ = false;
    showDiscStatus();
    updateMpris();
  });
  connect(session_, &DiscSession::stateChanged, this, [this](int kind, int choiceCount, int firstChoice) {
    if (kind == static_cast<int>(vcd::PbcEngine::State::Kind::Loading)) return;
    discState_ = kind;
    choiceCount_ = choiceCount;
    firstChoice_ = firstChoice;
    itemUnreadable_ = false;
    if (!session_->isIdle()) cutShort_ = false;
    showDiscStatus();
    updateMpris();
  });
  connect(session_, &DiscSession::startRequested, this, &MainWindow::startOver);
  connect(session_, &DiscSession::aboutToStop, this, [this]() {
    saveResumePoint(true);
    if (!session_->isIdle()) cutShort_ = true;
  });
  connect(session_, &DiscSession::itemUnreadable, this, [this]() {
    itemUnreadable_ = true;
    showDiscStatus();
  });
  connect(session_, &DiscSession::waitingChanged, this, [this]() {
    updateSleepInhibitor();
    updateMpris();
  });
  connect(session_, &DiscSession::driveOpenFinished, this, &MainWindow::onDriveOpenFinished);
  connect(session_, &DiscSession::discChanged, this, [this]() { readDrive(session_->source()); });
  connect(session_, &DiscSession::lookingForDiscChanged, this, &MainWindow::showDiscStatus);

  applyViewSettingsToUi();
}

void MainWindow::buildMenuBar() {
  buildFileMenu();
  buildPlaybackMenu();
  buildAudioMenu();
  buildViewMenu();
  buildLanguageMenu();
  buildAdvancedMenu();
  buildExperimentalMenu();
  buildInfoMenu();

  // Qt only fires a QAction's shortcut while the action belongs to a
  // visible widget, and fullscreen hides the menu bar: Space, F11, M,
  // Ctrl+arrows etc. all went dead until fullscreen was left. Adding the
  // shortcut-bearing actions to the window itself keeps them live. (They
  // die with the menu bar on retranslateUi(), which drops them from here.)
  for (QAction* action : menuBar()->findChildren<QAction*>()) {
    if (action->shortcut().isEmpty()) continue;
    addAction(action);
    // Once for each press: held down, they'd flip full screen or Pause back
    // and forth, or go through the disc's chapters. But volume and zoom go
    // in steps.
    if (!action->property(kRepeats).toBool()) action->setAutoRepeat(false);
  }

  applyMenuBarColors();
}

void MainWindow::applyMenuBarColors() {
  // Breeze (KDE) gives the menu bar its own "Header" colours from the KDE
  // colour scheme. When that scheme can't be read (AppImage/sandbox, a
  // different XDG config dir, ...) it falls back to light Breeze header
  // colours: dark text, while the bar itself still shows the window's dark
  // background - so the menus became unreadable. Pin the bar to the
  // application palette, the one every other widget here already uses.
  const QPalette p = QApplication::palette();
  menuBar()->setStyleSheet(
      QStringLiteral("QMenuBar { background: %1; color: %2; }"
                     "QMenuBar::item { background: transparent; padding: 4px 8px; }"
                     "QMenuBar::item:selected, QMenuBar::item:pressed { background: %3; color: %4; }")
          .arg(p.color(QPalette::Window).name(), p.color(QPalette::WindowText).name(),
               p.color(QPalette::Highlight).name(), p.color(QPalette::HighlightedText).name()));
}

bool MainWindow::event(QEvent* event) {
  // A dialog comes up by itself, about a disc in a drive that has just been
  // read, while the progress bar is being dragged: the window won't hear of
  // the mouse button's release, so that's it.
  if (event->type() == QEvent::WindowBlocked) seekBar_->setSliderDown(false);
  return QMainWindow::event(event);
}

void MainWindow::changeEvent(QEvent* event) {
  // Follow a system theme switch (light <-> dark) at runtime. (Of the two
  // events for it, ApplicationPaletteChange never gets here.)
  if (event->type() == QEvent::PaletteChange) applyMenuBarColors();
  // Into full screen or out of it, by toggleFullscreen() or the window
  // manager's own ways (a shortcut, the green button on a Mac). While the
  // window is being built, it can be the last one's saved state.
  if (event->type() == QEvent::WindowStateChange && fullscreenAction_ && isFullScreen() != laidOutForFullscreen_) {
    layOutForFullscreen(isFullScreen());
  }
  QMainWindow::changeEvent(event);
}

void MainWindow::buildFileMenu() {
  auto* fileMenu = menuBar()->addMenu(tr("&File"));
  QAction* openAction = fileMenu->addAction(tr("Open disc…"));
  openAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
  connect(openAction, &QAction::triggered, this, &MainWindow::openDiscDialog);
  addDriveMenu(fileMenu);
  QMenu* recentMenu = fileMenu->addMenu(tr("Recent discs"));
  recentMenu->setToolTipsVisible(true);
  // Filled on every open, so it reflects discs opened since (and files
  // that have gone or come back) without rebuilding the menu bar.
  connect(recentMenu, &QMenu::aboutToShow, this, [this, recentMenu]() { fillRecentDiscsMenu(recentMenu); });
  fileMenu->addSeparator();
  QAction* quitAction = fileMenu->addAction(tr("Exit"));
  connect(quitAction, &QAction::triggered, this, &MainWindow::close);
}

void MainWindow::buildPlaybackMenu() {
  auto* playbackMenu = menuBar()->addMenu(tr("&Playback"));
  QAction* playPauseAction = playbackMenu->addAction(tr("Play/Pause"));
  playPauseAction->setShortcut(QKeySequence(Qt::Key_Space));
  connect(playPauseAction, &QAction::triggered, this, &MainWindow::togglePlayPause);
  QAction* playAction = playbackMenu->addAction(tr("Play"));
  connect(playAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Play); });
  QAction* pauseAction = playbackMenu->addAction(tr("Pause"));
  connect(pauseAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Pause); });
  QAction* stopAction = playbackMenu->addAction(tr("Stop"));
  connect(stopAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Stop); });
  playbackMenu->addSeparator();
  QAction* nextAction = playbackMenu->addAction(tr("Next chapter"));
  nextAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Right")));
  connect(nextAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Next); });
  QAction* prevAction = playbackMenu->addAction(tr("Previous chapter"));
  prevAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Left")));
  connect(prevAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Prev); });
  QAction* menuAction = playbackMenu->addAction(tr("Disc menu"));
  menuAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+Up")));
  connect(menuAction, &QAction::triggered, this, [this]() { sendRemoteButton(vcd::RemoteButton::Return); });
  QMenu* chapterMenu = playbackMenu->addMenu(tr("Go to chapter"));
  connect(chapterMenu, &QMenu::aboutToShow, this, [this, chapterMenu]() { fillChapterMenu(chapterMenu); });
}

void MainWindow::fillChapterMenu(QMenu* menu) {
  menu->clear();
  const vcd::LoadedDisc* disc = session_->disc();
  if (!disc || disc->entriesFile.entries.empty()) {
    menu->addAction(tr("No chapters"))->setEnabled(false);
    return;
  }
  const std::vector<vcd::EntriesEntry>& entries = disc->entriesFile.entries;
  for (size_t i = 0; i < entries.size(); i++) {
    const vcd::EntriesEntry& entry = entries[i];
    // CD track 1 is the data track, so video track n is CD track n+1
    // (MPEGAV/AVSEQ0n.DAT). The start time comes from the MPEG timestamps
    // and is left out when they couldn't be read.
    const QString label =
        entry.trackSeconds >= 0
            ? tr("Chapter %1  (track %2, %3)").arg(i + 1).arg(entry.track - 1).arg(formatTime(entry.trackSeconds))
            : tr("Chapter %1  (track %2)").arg(i + 1).arg(entry.track - 1);
    QAction* action = menu->addAction(label);
    const int index = static_cast<int>(i);
    connect(action, &QAction::triggered, this, [this, index]() { session_->jumpToChapter(index); });
  }
}

void MainWindow::buildAudioMenu() {
  auto* audioMenu = menuBar()->addMenu(tr("&Audio"));
  QAction* volUpAction = audioMenu->addAction(tr("Volume up"));
  volUpAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Up")));
  volUpAction->setProperty(kRepeats, true);
  connect(volUpAction, &QAction::triggered, this, [this]() {
    const double v = std::min(100.0, player_->getProperty("volume").toDouble() + 5);
    player_->setPropertyDouble("volume", v);
  });
  QAction* volDownAction = audioMenu->addAction(tr("Volume down"));
  volDownAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Down")));
  volDownAction->setProperty(kRepeats, true);
  connect(volDownAction, &QAction::triggered, this, [this]() {
    const double v = std::max(0.0, player_->getProperty("volume").toDouble() - 5);
    player_->setPropertyDouble("volume", v);
  });
  audioMenu->addSeparator();
  muteAction_ = audioMenu->addAction(tr("Mute"));
  muteAction_->setCheckable(true);
  muteAction_->setShortcut(QKeySequence(QStringLiteral("M")));
  connect(muteAction_, &QAction::triggered, this, &MainWindow::toggleMute);
  audioMenu->addSeparator();
  audioChannelsMenu_ = audioMenu->addMenu(tr("Channels (karaoke)"));
  addAudioChannelActions(audioChannelsMenu_);
}

void MainWindow::addAudioChannelActions(QMenu* menu) {
  auto* group = new QActionGroup(menu);
  group->setExclusive(true);
  const std::pair<QString, QString> modes[] = {
      {QStringLiteral("stereo"), tr("Stereo")},
      {QStringLiteral("left"), tr("Left channel only")},
      {QStringLiteral("right"), tr("Right channel only")},
  };
  for (const auto& [mode, label] : modes) {
    QAction* action = menu->addAction(label);
    action->setCheckable(true);
    action->setChecked(audioChannels_ == mode);
    action->setData(mode);
    group->addAction(action);
    connect(action, &QAction::triggered, this, [this, mode = mode]() { setAudioChannels(mode); });
  }
}

void MainWindow::setAudioChannels(const QString& mode) {
  audioChannels_ = mode;
  // The chosen channel goes to both speakers, so a karaoke disc plays with
  // or without its vocals instead of with them on one side only.
  QString filter;
  if (mode == QStringLiteral("left")) {
    filter = QStringLiteral("lavfi=[pan=stereo|c0=c0|c1=c0]");
  } else if (mode == QStringLiteral("right")) {
    filter = QStringLiteral("lavfi=[pan=stereo|c0=c1|c1=c1]");
  }
  player_->setPropertyString("af", filter);
  if (audioChannelsMenu_) {
    for (QAction* action : audioChannelsMenu_->actions()) action->setChecked(action->data().toString() == mode);
  }
}

void MainWindow::buildViewMenu() {
  auto* viewMenu = menuBar()->addMenu(tr("&View"));
  QAction* screenshotAction = viewMenu->addAction(tr("Take screenshot"));
  screenshotAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
  connect(screenshotAction, &QAction::triggered, this, &MainWindow::takeScreenshot);
  viewMenu->addSeparator();
  fullscreenAction_ = viewMenu->addAction(tr("Fullscreen"));
  fullscreenAction_->setCheckable(true);
  fullscreenAction_->setShortcut(QKeySequence(Qt::Key_F11));
  connect(fullscreenAction_, &QAction::triggered, this, &MainWindow::toggleFullscreen);
  alwaysOnTopAction_ = viewMenu->addAction(tr("Always on top"));
  alwaysOnTopAction_->setCheckable(true);
  connect(alwaysOnTopAction_, &QAction::triggered, this, &MainWindow::toggleAlwaysOnTop);
  viewMenu->addSeparator();
  auto* zoomMenu = viewMenu->addMenu(tr("Zoom"));
  QAction* zoomInAction = zoomMenu->addAction(tr("Zoom in"));
  zoomInAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+=")));
  zoomInAction->setProperty(kRepeats, true);
  connect(zoomInAction, &QAction::triggered, this, [this]() { applyZoom(ZoomDirection::In); });
  QAction* zoomOutAction = zoomMenu->addAction(tr("Zoom out"));
  zoomOutAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+-")));
  zoomOutAction->setProperty(kRepeats, true);
  connect(zoomOutAction, &QAction::triggered, this, [this]() { applyZoom(ZoomDirection::Out); });
  QAction* zoomResetAction = zoomMenu->addAction(tr("Reset zoom"));
  zoomResetAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+0")));
  connect(zoomResetAction, &QAction::triggered, this, [this]() { applyZoom(ZoomDirection::Reset); });
  viewMenu->addSeparator();
  showProgressBarAction_ = viewMenu->addAction(tr("Progress bar"));
  showProgressBarAction_->setCheckable(true);
  showProgressBarAction_->setChecked(showProgressBarSetting_);
  connect(showProgressBarAction_, &QAction::triggered, this, &MainWindow::setShowProgressBar);
  showTimeLabelAction_ = viewMenu->addAction(tr("Time label"));
  showTimeLabelAction_->setCheckable(true);
  showTimeLabelAction_->setChecked(showTimeLabelSetting_);
  connect(showTimeLabelAction_, &QAction::triggered, this, &MainWindow::setShowTimeLabel);
  viewMenu->addSeparator();
  showRemoteAction_ = viewMenu->addAction(tr("Remote panel"));
  showRemoteAction_->setCheckable(true);
  showRemoteAction_->setChecked(showRemote_);
  connect(showRemoteAction_, &QAction::triggered, this, &MainWindow::toggleRemotePanel);
}

void MainWindow::buildLanguageMenu() {
  auto* languageMenu = menuBar()->addMenu(tr("&Language"));
  auto* languageGroup = new QActionGroup(languageMenu);
  languageGroup->setExclusive(true);
  QAction* englishAction = languageMenu->addAction(QStringLiteral("English"));
  englishAction->setCheckable(true);
  englishAction->setChecked(currentLanguage_ == QStringLiteral("en"));
  languageGroup->addAction(englishAction);
  connect(englishAction, &QAction::triggered, this, [this]() { setLanguage(QStringLiteral("en")); });
  QAction* italianAction = languageMenu->addAction(QStringLiteral("Italiano"));
  italianAction->setCheckable(true);
  italianAction->setChecked(currentLanguage_ == QStringLiteral("it"));
  languageGroup->addAction(italianAction);
  connect(italianAction, &QAction::triggered, this, [this]() { setLanguage(QStringLiteral("it")); });
}

void MainWindow::buildAdvancedMenu() {
  auto* advancedMenu = menuBar()->addMenu(tr("&Advanced"));
  auto* renderingMenu = advancedMenu->addMenu(tr("Rendering"));
  auto* renderingGroup = new QActionGroup(renderingMenu);
  renderingGroup->setExclusive(true);
  QAction* renderAutoAction = renderingMenu->addAction(tr("Automatic (recommended)"));
  renderAutoAction->setCheckable(true);
  renderAutoAction->setChecked(renderBackendSetting_ == QStringLiteral("auto"));
  renderingGroup->addAction(renderAutoAction);
  connect(renderAutoAction, &QAction::triggered, this, [this]() { setRenderBackendSetting(QStringLiteral("auto")); });
  QAction* renderSwAction = renderingMenu->addAction(tr("Software"));
  renderSwAction->setCheckable(true);
  renderSwAction->setChecked(renderBackendSetting_ == QStringLiteral("software"));
  renderingGroup->addAction(renderSwAction);
  connect(renderSwAction, &QAction::triggered, this, [this]() { setRenderBackendSetting(QStringLiteral("software")); });
  QAction* renderHwAction = renderingMenu->addAction(tr("Hardware (GPU)"));
  renderHwAction->setCheckable(true);
  renderHwAction->setChecked(renderBackendSetting_ == QStringLiteral("hardware"));
  renderingGroup->addAction(renderHwAction);
  connect(renderHwAction, &QAction::triggered, this, [this]() { setRenderBackendSetting(QStringLiteral("hardware")); });
}

void MainWindow::buildExperimentalMenu() {
  auto* experimentalMenu = menuBar()->addMenu(tr("&Experimental"));
  auto* upscalingMenu = experimentalMenu->addMenu(tr("GPU upscaling"));
  auto* upscalingGroup = new QActionGroup(upscalingMenu);
  upscalingGroup->setExclusive(true);
  for (const UpscalerPreset& preset : UpscalerPresets()) {
    QAction* action = upscalingMenu->addAction(tr(preset.label));
    action->setCheckable(true);
    action->setChecked(upscaler_ == QLatin1String(preset.id));
    upscalingGroup->addAction(action);
    const QString id = QString::fromLatin1(preset.id);
    connect(action, &QAction::triggered, this, [this, id]() { setUpscaler(id); });
    if (id == QStringLiteral("off")) upscalingMenu->addSeparator();
  }
  cpuUpscalingAction_ = experimentalMenu->addAction(tr("CPU upscaling (sharpen, no GPU needed)"));
  cpuUpscalingAction_->setCheckable(true);
  cpuUpscalingAction_->setChecked(cpuUpscalingEnabled_);
  connect(cpuUpscalingAction_, &QAction::triggered, this, &MainWindow::setCpuUpscalingEnabled);
}

void MainWindow::buildInfoMenu() {
  auto* infoMenu = menuBar()->addMenu(tr("&Info"));
  connect(infoMenu->addAction(tr("Disc information…")), &QAction::triggered, this, &MainWindow::showDiscInfoDialog);
  infoMenu->addSeparator();
  QAction* aboutAction = infoMenu->addAction(tr("About VCD Player"));
  connect(aboutAction, &QAction::triggered, this, &MainWindow::showAboutDialog);
}

QMenu* MainWindow::buildContextMenu() {
  // Rebuilt on every open (VLC-style) so the checkboxes always reflect the
  // current state, independent of the menu bar.
  auto* menu = new QMenu(this);
  menu->setAttribute(Qt::WA_DeleteOnClose);

  connect(menu->addAction(tr("Play")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Play); });
  connect(menu->addAction(tr("Pause")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Pause); });
  connect(menu->addAction(tr("Stop")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Stop); });
  menu->addSeparator();
  connect(menu->addAction(tr("Next chapter")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Next); });
  connect(menu->addAction(tr("Previous chapter")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Prev); });
  connect(menu->addAction(tr("Disc menu")), &QAction::triggered, this,
          [this]() { sendRemoteButton(vcd::RemoteButton::Return); });
  fillChapterMenu(menu->addMenu(tr("Go to chapter")));
  menu->addSeparator();

  auto* audioMenu = menu->addMenu(tr("Audio"));
  connect(audioMenu->addAction(tr("Volume up")), &QAction::triggered, this, [this]() {
    const double v = std::min(100.0, player_->getProperty("volume").toDouble() + 5);
    player_->setPropertyDouble("volume", v);
  });
  connect(audioMenu->addAction(tr("Volume down")), &QAction::triggered, this, [this]() {
    const double v = std::max(0.0, player_->getProperty("volume").toDouble() - 5);
    player_->setPropertyDouble("volume", v);
  });
  audioMenu->addSeparator();
  QAction* muteItem = audioMenu->addAction(tr("Mute"));
  muteItem->setCheckable(true);
  muteItem->setChecked(player_->getProperty("mute").toBool());
  connect(muteItem, &QAction::triggered, this, &MainWindow::toggleMute);
  audioMenu->addSeparator();
  addAudioChannelActions(audioMenu->addMenu(tr("Channels (karaoke)")));
  menu->addSeparator();

  connect(menu->addAction(tr("Take screenshot")), &QAction::triggered, this, &MainWindow::takeScreenshot);
  menu->addSeparator();

  QAction* fsItem = menu->addAction(tr("Fullscreen"));
  fsItem->setCheckable(true);
  fsItem->setChecked(isFullScreen());
  connect(fsItem, &QAction::triggered, this, &MainWindow::toggleFullscreen);
  QAction* aotItem = menu->addAction(tr("Always on top"));
  aotItem->setCheckable(true);
  aotItem->setChecked(windowFlags().testFlag(Qt::WindowStaysOnTopHint));
  connect(aotItem, &QAction::triggered, this, &MainWindow::toggleAlwaysOnTop);

  auto* zoomMenu = menu->addMenu(tr("Zoom"));
  connect(zoomMenu->addAction(tr("Zoom in")), &QAction::triggered, this, [this]() { applyZoom(ZoomDirection::In); });
  connect(zoomMenu->addAction(tr("Zoom out")), &QAction::triggered, this, [this]() { applyZoom(ZoomDirection::Out); });
  connect(zoomMenu->addAction(tr("Reset zoom")), &QAction::triggered, this,
          [this]() { applyZoom(ZoomDirection::Reset); });
  menu->addSeparator();

  QAction* progressItem = menu->addAction(tr("Progress bar"));
  progressItem->setCheckable(true);
  progressItem->setChecked(showProgressBarSetting_);
  connect(progressItem, &QAction::triggered, this, &MainWindow::setShowProgressBar);
  QAction* timeItem = menu->addAction(tr("Time label"));
  timeItem->setCheckable(true);
  timeItem->setChecked(showTimeLabelSetting_);
  connect(timeItem, &QAction::triggered, this, &MainWindow::setShowTimeLabel);
  menu->addSeparator();
  QAction* remoteItem = menu->addAction(tr("Remote panel"));
  remoteItem->setCheckable(true);
  remoteItem->setChecked(showRemote_);
  connect(remoteItem, &QAction::triggered, this, &MainWindow::toggleRemotePanel);
  menu->addSeparator();

  connect(menu->addAction(tr("Open disc…")), &QAction::triggered, this, &MainWindow::openDiscDialog);
  addDriveMenu(menu);
  menu->addSeparator();
  connect(menu->addAction(tr("Exit")), &QAction::triggered, this, &MainWindow::close);

  return menu;
}

void MainWindow::showContextMenuAt(const QPoint& globalPos) { buildContextMenu()->popup(globalPos); }

void MainWindow::contextMenuEvent(QContextMenuEvent* event) { showContextMenuAt(event->globalPos()); }

void MainWindow::openDiscDialog() {
  // Both ways: GTK's file dialog, for one, tells upper from lower case, and
  // the files of older rips are often all in capitals.
  const QString path =
      QFileDialog::getOpenFileName(this, tr("Open VCD disc (.cue)"), QString(),
                                   tr("CUE files (*.cue *.CUE)") + QStringLiteral(";;") + tr("All files (*)"));
  if (!path.isEmpty()) openDiscPath(path);
}

void MainWindow::addDriveMenu(QMenu* parent) {
#ifdef VCDPLAYER_HAVE_CD_DRIVES
  QMenu* menu = parent->addMenu(tr("Open from drive"));
  connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
    menu->clear();
    session_->findDrives([this, menu = QPointer<QMenu>(menu)](const std::vector<vcd::DriveInfo>& drives) {
      if (!menu) return;  // a context menu, closed meanwhile
      menu->clear();
      if (drives.empty()) menu->addAction(tr("No CD/DVD drive found"))->setEnabled(false);
      for (const vcd::DriveInfo& drive : drives) {
        const QString device = QString::fromStdString(drive.device);
        const QString text =
            drive.model.empty() ? device : QStringLiteral("%1 (%2)").arg(QString::fromStdString(drive.model), device);
        connect(menu->addAction(text), &QAction::triggered, this, [this, device]() { openDrive(device); });
      }
    });
    if (menu->isEmpty()) menu->addAction(tr("Looking for drives…"))->setEnabled(false);
  });
#else
  (void)parent;
#endif
}

void MainWindow::openDrive(const QString& device) {
  saveResumePoint();  // for the disc being replaced, if any
  readDrive(device);
}

void MainWindow::readDrive(const QString& device) {
#ifdef VCDPLAYER_HAVE_CD_DRIVES
  // The busy cursor is popped by onDriveOpenFinished(), which follows
  // every DiscSession::openDrive() exactly once.
  QGuiApplication::setOverrideCursor(Qt::BusyCursor);
  session_->openDrive(device);
  remote_->setStatus(tr("Reading the disc in %1…").arg(device));
#else
  (void)device;
#endif
}

void MainWindow::onDriveOpenFinished(bool ok, const QString& errorMessage) {
  QGuiApplication::restoreOverrideCursor();
  if (!ok) {
    if (errorMessage.isEmpty()) return;  // superseded by a later open, which reports for itself
    showDiscStatus();                    // of the disc open before, if any: it's still loaded and playing
    QMessageBox::critical(this, tr("Error opening disc"), errorMessage);
    return;
  }
  const QString volume = QString::fromStdString(session_->disc()->volumeId).trimmed();
  currentDiscName_ = volume.isEmpty() ? session_->source() : QStringLiteral("%1 (%2)").arg(volume, session_->source());
  updateWindowTitle();
  if (!offerResume(resumeKey())) session_->start();
}

QString MainWindow::resumeKey() const {
  const vcd::LoadedDisc* disc = session_->disc();
  if (!disc) return {};
  if (!session_->isFromDrive()) return QFileInfo(session_->source()).absoluteFilePath();
  const int64_t sectors = disc->image.regions.empty() ? 0 : disc->image.regions.back().count;
  return QStringLiteral("disc:%1:%2").arg(QString::fromStdString(disc->volumeId).trimmed()).arg(sectors);
}

void MainWindow::addRecentDisc(const QString& cuePath) {
  const QString path = QFileInfo(cuePath).absoluteFilePath();
  QStringList recent = QSettings().value(QStringLiteral("recentDiscs")).toStringList();
  recent.removeAll(path);
  recent.prepend(path);
  while (recent.size() > kMaxRecentDiscs) recent.removeLast();
  QSettings().setValue(QStringLiteral("recentDiscs"), recent);
}

void MainWindow::fillRecentDiscsMenu(QMenu* menu) {
  menu->clear();
  QStringList recent = QSettings().value(QStringLiteral("recentDiscs")).toStringList();
  // Those that aren't there now would only fail to open. Left out, but not
  // forgotten: they may be on a disk that isn't plugged in.
  recent.erase(std::remove_if(recent.begin(), recent.end(), [](const QString& p) { return !QFileInfo::exists(p); }),
               recent.end());

  if (recent.isEmpty()) {
    menu->addAction(tr("No recent discs"))->setEnabled(false);
    return;
  }
  for (int i = 0; i < recent.size(); i++) {
    const QFileInfo info(recent[i]);
    // Rips usually sit in a folder named after the disc, which says more
    // than the .cue name does (I_ROTEO.CUE vs "I Roteo e la magia ...");
    // the file name is added when that alone would be ambiguous.
    const QString folder = info.dir().dirName();
    const auto sameFolder = std::count_if(recent.begin(), recent.end(), [&info](const QString& p) {
      return QFileInfo(p).absolutePath() == info.absolutePath();
    });
    QString name = folder;
    if (folder.isEmpty()) {
      name = info.fileName();
    } else if (sameFolder > 1) {
      name = QStringLiteral("%1 (%2)").arg(folder, info.fileName());
    }
    // Mnemonics 1-9 then 0, like a numeric keypad.
    name.replace(QLatin1Char('&'), QStringLiteral("&&"));  // a literal '&', not a mnemonic
    QAction* action = menu->addAction(QStringLiteral("&%1  %2").arg((i + 1) % 10).arg(name));
    action->setToolTip(QDir::toNativeSeparators(recent[i]));
    const QString path = recent[i];
    connect(action, &QAction::triggered, this, [this, path]() { openDiscPath(path); });
  }
  menu->addSeparator();
  connect(menu->addAction(tr("Clear list")), &QAction::triggered, this,
          []() { QSettings().remove(QStringLiteral("recentDiscs")); });
}

// The "resume" setting: one map per disc, most recent first, keyed by the
// .cue's absolute path. Fields mirror vcd::PbcEngine::ResumePoint, plus
// "time", the position within that stream in seconds.
namespace {

QVariantList loadResumeList() { return QSettings().value(QStringLiteral("resume")).toList(); }

QVariantList withoutDisc(QVariantList list, const QString& path) {
  list.erase(std::remove_if(list.begin(), list.end(),
                            [&path](const QVariant& v) { return v.toMap().value(QStringLiteral("path")) == path; }),
             list.end());
  return list;
}

// Whether a stream is one of the disc's videos, or part of one, rather than a
// picture or clip of its menus.
bool isVideo(const vcd::LoadedDisc& disc, int64_t streamLba) {
  return std::any_of(disc.trackStreams.begin(), disc.trackStreams.end(), [streamLba](const auto& track) {
    const vcd::StreamRef& video = track.second;
    return streamLba >= video.lba && streamLba < video.lba + video.sectorCount;
  });
}

}  // namespace

void MainWindow::saveResumePoint(bool unasked) {
  const vcd::LoadedDisc* disc = session_->disc();
  if (!disc) return;
  const std::optional<vcd::PbcEngine::ResumePoint> point = session_->resumePoint();
  const QVariant length = player_->getProperty("duration");  // not for one that's damaged at its end
  const QVariant position = player_->getProperty("time-pos");
  // The disc hasn't started, while it's being asked whether to resume it, or
  // the video is still being opened, or looked through for where to go on,
  // which takes a drive some time: what was saved still holds.
  const bool notYet = point && !position.isValid();
  if (discState_ == static_cast<int>(vcd::PbcEngine::State::Kind::Loading) || cutShort_ || (notYet && !unasked)) return;

  const double time = notYet ? session_->itemStart() : position.toDouble();
  const double duration = length.isValid() ? length.toDouble() : std::numeric_limits<double>::infinity();
  // Anything else (a menu, stopped, the end, a still, the first or last
  // moments of a video) means the disc was left on purpose: forget it. If
  // it wasn't, any moment of a video will do.
  const bool inTheMiddle = duration >= kResumeMinDuration && time >= kResumeMargin && time <= duration - kResumeMargin;
  const QString path = resumeKey();
  QVariantList list = withoutDisc(loadResumeList(), path);
  if (point && (inTheMiddle || (unasked && isVideo(*disc, point->streamLba)))) {
    list.prepend(QVariantMap{
        {QStringLiteral("path"), path},
        {QStringLiteral("lba"), static_cast<qlonglong>(point->streamLba)},
        {QStringLiteral("sectors"), static_cast<qlonglong>(point->streamSectors)},
        {QStringLiteral("track"), point->plainTrack},
        {QStringLiteral("psd"), static_cast<qlonglong>(point->psdOffset)},
        {QStringLiteral("index"), point->playlistIndex},
        {QStringLiteral("time"), time},
    });
    while (list.size() > kMaxResumePoints) list.removeLast();
  }
  QSettings().setValue(QStringLiteral("resume"), list);
}

bool MainWindow::offerResume(const QString& path) {
  for (const QVariant& v : loadResumeList()) {
    const QVariantMap m = v.toMap();
    if (m.value(QStringLiteral("path")).toString() != path) continue;
    vcd::PbcEngine::ResumePoint point;
    point.streamLba = m.value(QStringLiteral("lba")).toLongLong();
    point.streamSectors = m.value(QStringLiteral("sectors")).toLongLong();
    point.plainTrack = m.value(QStringLiteral("track")).toInt();
    point.psdOffset = m.value(QStringLiteral("psd")).toLongLong();
    point.playlistIndex = m.value(QStringLiteral("index")).toInt();
    const double time = m.value(QStringLiteral("time")).toDouble();

    askingToResume_ = true;
    const auto answer =
        QMessageBox::question(this, tr("Resume playback"), tr("Resume where you left off (%1)?").arg(formatTime(time)),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    askingToResume_ = false;
    if (resumeKey() != path) return true;  // another disc was opened meanwhile, and is on its way already
    const bool resumed = answer == QMessageBox::Yes && session_->resume(point, time);
    // Used up, unless it's where the disc is now: closing it saves a fresh
    // one, as soon as there is one (see saveResumePoint()).
    if (!resumed) QSettings().setValue(QStringLiteral("resume"), withoutDisc(loadResumeList(), path));
    return resumed;
  }
  return false;
}

void MainWindow::openDiscPath(const QString& cuePath) {
  saveResumePoint();  // for the disc being replaced, if any
  QString error;
  if (!session_->openDiscPath(cuePath, &error)) {
    // The disc open before (if any) is still loaded and playing: leave its
    // title alone, and show its status again (a drive open this superseded
    // may have replaced it).
    showDiscStatus();
    QMessageBox::critical(this, tr("Error opening disc"), error);
    return;
  }
  currentDiscName_ = QFileInfo(cuePath).fileName();
  updateWindowTitle();
  addRecentDisc(cuePath);
  if (!offerResume(resumeKey())) session_->start();
}

void MainWindow::startOver() {
  if (!cutShort_ || !offerResume(resumeKey())) session_->start();
}

void MainWindow::sendRemoteButton(vcd::RemoteButton btn, int number) {
  if (askingToResume_) return;  // the desktop's media keys still get here: the question comes first
  session_->sendRemoteButton(btn, number);
}

void MainWindow::togglePlayPause() {
  // mpv pauses by itself at the end of an item, which isn't to say that the
  // disc does.
  const bool goingOn = session_->isWaiting() || !(session_->isIdle() || player_->getProperty("pause").toBool());
  sendRemoteButton(goingOn ? vcd::RemoteButton::Pause : vcd::RemoteButton::Play);
}

void MainWindow::applyZoom(ZoomDirection direction) {
  switch (direction) {
    case ZoomDirection::Reset:
      player_->setPropertyDouble("video-zoom", 0);
      break;
    case ZoomDirection::In:
      player_->command({"add", "video-zoom", "0.1"});
      break;
    case ZoomDirection::Out:
      player_->command({"add", "video-zoom", "-0.1"});
      break;
  }
}

void MainWindow::toggleFullscreen() {
  saveWindowGeometry();
  // Not showFullScreen() and showNormal(), which forget that the window was
  // maximized. The rest follows in changeEvent().
  setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void MainWindow::layOutForFullscreen(bool fullscreen) {
  laidOutForFullscreen_ = fullscreen;
  // The video and black around it, edge to edge.
  const int margin = fullscreen ? 0 : kWindowMargin;
  centralWidget()->layout()->setContentsMargins(margin, margin, margin, margin);
  QPalette palette;  // the application's, unless set otherwise
  if (fullscreen) palette.setColor(QPalette::Window, Qt::black);
  centralWidget()->setPalette(palette);
  centralWidget()->setAutoFillBackground(fullscreen);
  menuBar()->setVisible(!fullscreen);
  panelToggleButton_->setVisible(!fullscreen);
  setRemoteVisible(!fullscreen && showRemote_);
  progressRow_->setVisible(!fullscreen && (showProgressBarSetting_ || showTimeLabelSetting_));
  fullscreenAction_->setChecked(fullscreen);
}

void MainWindow::toggleAlwaysOnTop() {
  const bool newState = !windowFlags().testFlag(Qt::WindowStaysOnTopHint);
  setWindowFlag(Qt::WindowStaysOnTopHint, newState);
  show();
  if (alwaysOnTopAction_) alwaysOnTopAction_->setChecked(newState);
}

void MainWindow::toggleMute() {
  const bool newState = !player_->getProperty("mute").toBool();
  player_->setPropertyFlag("mute", newState);
}

void MainWindow::toggleRemotePanel() {
  showRemote_ = !showRemote_;
  QSettings().setValue(QStringLiteral("view/remotePanel"), showRemote_);
  if (showRemoteAction_) showRemoteAction_->setChecked(showRemote_);
  applyViewSettingsToUi();
}

void MainWindow::setShowProgressBar(bool show) {
  showProgressBarSetting_ = show;
  QSettings().setValue(QStringLiteral("view/progressBar"), show);
  if (showProgressBarAction_) showProgressBarAction_->setChecked(show);
  applyViewSettingsToUi();
}

void MainWindow::setShowTimeLabel(bool show) {
  showTimeLabelSetting_ = show;
  QSettings().setValue(QStringLiteral("view/timeLabel"), show);
  if (showTimeLabelAction_) showTimeLabelAction_->setChecked(show);
  applyViewSettingsToUi();
}

void MainWindow::takeScreenshot() {
  if (!player_->hasVideo()) {
    showBriefly(tr("No screenshot taken: there's no picture to save."));
    return;
  }
  // The file is named here rather than by mpv, which refuses to take two in
  // the same second.
  const QDir dir(ScreenshotDir());
  const QString name =
      QStringLiteral("vcdplayer-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
  QString file = dir.filePath(name + QStringLiteral(".jpg"));
  for (int n = 2; QFileInfo::exists(file); n++) file = dir.filePath(QStringLiteral("%1-%2.jpg").arg(name).arg(n));
  const bool saved = dir.mkpath(QStringLiteral(".")) && player_->command({"screenshot-to-file", file}) >= 0;
  showBriefly(saved ? tr("Screenshot saved to %1").arg(QDir::toNativeSeparators(file))
                    : tr("The screenshot couldn't be saved to %1").arg(QDir::toNativeSeparators(dir.path())));
}

void MainWindow::showBriefly(const QString& message) {
  constexpr int kMessageMs = 3000;
  statusBar()->show();
  statusBar()->showMessage(message, kMessageMs);
}

void MainWindow::showAboutDialog() {
  QMessageBox box(this);
  box.setWindowTitle(tr("About VCD Player"));
  box.setIconPixmap(windowIcon().pixmap(64, 64));
  box.setTextFormat(Qt::RichText);
  // The heading (name + version) isn't translatable text; the rest is.
  box.setText(QStringLiteral("<h3>VCD Player %1</h3>").arg(QCoreApplication::applicationVersion()) +
              tr("<p>A native Video CD player with full PBC (Playback Control) menu support.</p>"
                 "<p>Built with Qt %1 and libmpv.</p>"
                 "<p>Experimental GPU upscaling uses third-party mpv shaders: Anime4K, FSRCNNX, RAVU and AMD "
                 "FidelityFX FSR/CAS (MIT and LGPL-3.0 licensed; see shaders/README.md).</p>")
                  .arg(QString::fromLatin1(QT_VERSION_STR)));
  QPushButton* reportButton = box.addButton(tr("Report an issue"), QMessageBox::ActionRole);
  box.addButton(QMessageBox::Ok);
  box.exec();
  if (box.clickedButton() == reportButton) {
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/anto294/VCDPlayer/issues")));
  }
}

void MainWindow::showDiscInfoDialog() {
  const vcd::LoadedDisc* disc = session_->disc();
  if (!disc) {
    QMessageBox::information(this, tr("Disc information"), tr("No disc is open."));
    return;
  }
  auto text = [](const std::string& s) { return QString::fromStdString(s).trimmed().toHtmlEscaped(); };
  auto row = [](const QString& label, const QString& value) {
    return QStringLiteral("<tr><td style='padding-right:16px'><b>%1</b></td><td>%2</td></tr>").arg(label, value);
  };

  const vcd::VcdInfo& info = disc->info;
  QString rows;
  rows += row(session_->isFromDrive() ? tr("Drive") : tr("File"),
              QDir::toNativeSeparators(session_->source()).toHtmlEscaped());
  rows += row(tr("Volume"), text(disc->volumeId));
  if (!text(info.album).isEmpty()) {
    rows += row(tr("Album"), info.totalCds > 1
                                 ? tr("%1 (disc %2 of %3)").arg(text(info.album)).arg(info.thisCd).arg(info.totalCds)
                                 : text(info.album));
  }
  // Video CD 1.1 has 1.0's version number, and a system profile tag of 1.
  const int versionMinor = info.versionMajor == 1 && info.systemProfileTag == 1 ? 1 : 0;
  rows += row(tr("Format"), QStringLiteral("%1 %2.%3").arg(text(info.id)).arg(info.versionMajor).arg(versionMinor));
  rows += row(tr("Playback control (PBC)"), discHasPbc_ ? tr("Yes") : tr("No"));

  // Video track n is CD track n+1; lengths come from the MPEG timestamps.
  QStringList tracks;
  double total = 0;
  bool allKnown = true;
  for (const auto& [number, stream] : disc->trackStreams) {
    allKnown = allKnown && stream.seconds >= 0;
    total += std::max(0.0, stream.seconds);
    tracks << tr("%1: %2").arg(number - 1).arg(stream.seconds >= 0 ? formatTime(stream.seconds) : QStringLiteral("?"));
  }
  rows += row(tr("Video tracks"), allKnown ? tr("%1 (total %2)").arg(disc->trackStreams.size()).arg(formatTime(total))
                                           : QString::number(disc->trackStreams.size()));
  rows += row(QString(), tracks.join(QStringLiteral("<br>")));
  rows += row(tr("Chapters"), QString::number(disc->entriesFile.entries.size()));
  rows += row(tr("Menu pictures and clips"), QString::number(disc->segmentStreams.size()));

  QMessageBox box(this);
  box.setWindowTitle(tr("Disc information"));
  box.setTextFormat(Qt::RichText);
  box.setText(QStringLiteral("<table>%1</table>").arg(rows));
  box.setTextInteractionFlags(Qt::TextSelectableByMouse);
  box.exec();
}

void MainWindow::setRenderBackendSetting(const QString& value) {
  if (value == renderBackendSetting_) return;
  renderBackendSetting_ = value;
  QSettings().setValue(QStringLiteral("renderBackend"), value);
  QMessageBox::information(this, tr("Restart required"),
                           tr("The new rendering setting will take effect the next time VCD Player starts."));
}

void MainWindow::setUpscaler(const QString& id) {
  if (id == upscaler_) return;
  upscaler_ = id;
  QSettings().setValue(QStringLiteral("upscaler"), id);
  // A plain mpv option, applied to the already-running instance right away
  // — no restart needed, unlike the render backend itself.
  player_->setPropertyString("glsl-shaders", UpscalerShaderList(id));
  if (id != QStringLiteral("off") && player_->renderBackend() != MpvPlayer::RenderBackend::OpenGL) {
    QMessageBox::information(
        this, tr("GPU upscaling"),
        tr("GPU upscaling only has an effect with the Hardware (GPU) rendering backend, which isn't active right "
           "now. Switch to it from Advanced > Rendering and restart VCD Player."));
  }
}

void MainWindow::setCpuUpscalingEnabled(bool enabled) {
  cpuUpscalingEnabled_ = enabled;
  QSettings().setValue(QStringLiteral("cpuUpscaling"), enabled);
  applyCpuUpscaling(player_, enabled);
  // Without this, mpv's SW backend just keeps using the scaler it built
  // before this toggle — it only reconfigures on a target-size change, not
  // on these options changing (see refreshSoftwareScaler()) — so the change
  // above would otherwise silently do nothing until the window is resized.
  player_->refreshSoftwareScaler();
  // refreshSoftwareScaler() only primes mpv to reconfigure on the *next*
  // render() call — during active playback that happens within one frame
  // on its own, but paused/idle nothing repaints VideoWidget until
  // something else does, which reads as "the toggle did nothing" even
  // though it took effect internally. Forcing one paintEvent now makes it
  // visible immediately regardless of play state.
  video_->update();
  if (enabled && player_->renderBackend() == MpvPlayer::RenderBackend::OpenGL) {
    QMessageBox::information(
        this, tr("CPU upscaling"),
        tr("CPU upscaling only affects mpv's Software rendering path; the Hardware (GPU) backend is active right "
           "now, so this has no visible effect until you switch back to Software from Advanced > Rendering."));
  }
}

void MainWindow::setLanguage(const QString& languageCode) {
  if (languageCode == currentLanguage_) return;
  currentLanguage_ = languageCode;
  QSettings().setValue(QStringLiteral("language"), currentLanguage_);
  loadTranslations();
  retranslateUi();
}

void MainWindow::loadTranslations() {
  for (QTranslator* old : std::exchange(translators_, {})) delete old;  // which uninstalls it
  if (currentLanguage_ == QStringLiteral("en")) return;                 // what the texts are written in

  // Qt's own texts (its file dialog, where the system hasn't got one), if
  // this Qt comes with its translations; then ours, which come first.
  const std::pair<QString, QString> files[] = {
      {QStringLiteral("qtbase_") + currentLanguage_, QLibraryInfo::path(QLibraryInfo::TranslationsPath)},
      {QStringLiteral("vcdplayer_") + currentLanguage_, QStringLiteral(":/i18n")},
  };
  bool translated = false;  // by ours, the last one
  for (const auto& [name, folder] : files) {
    auto* translator = new QTranslator(this);
    translated = translator->load(name, folder);
    if (translated) {
      qApp->installTranslator(translator);
      translators_.append(translator);
    } else {
      delete translator;
    }
  }
  if (!translated) currentLanguage_ = QStringLiteral("en");  // a language there's no translation for
}

void MainWindow::retranslateUi() {
  // installTranslator() only affects tr() calls made from now on: widgets
  // built earlier keep their old-language text until we explicitly rebuild
  // them. The menu bar is cheap to throw away and recreate (setMenuBar()
  // deletes the previous one); RemotePanel instead exposes its own
  // retranslateUi() that resets each stored widget's text in place.
  setMenuBar(new QMenuBar(this));
  buildMenuBar();
  fullscreenAction_->setChecked(isFullScreen());
  alwaysOnTopAction_->setChecked(windowFlags().testFlag(Qt::WindowStaysOnTopHint));
  muteAction_->setChecked(player_->getProperty("mute").toBool());
  showProgressBarAction_->setChecked(showProgressBarSetting_);
  showTimeLabelAction_->setChecked(showTimeLabelSetting_);
  showRemoteAction_->setChecked(showRemote_);

  remote_->retranslateUi();
  showDiscStatus();
  updateWindowTitle();
}

void MainWindow::applyViewSettingsToUi() {
  if (!isFullScreen()) {
    setRemoteVisible(showRemote_);
    progressRow_->setVisible(showProgressBarSetting_ || showTimeLabelSetting_);
  }
  seekBar_->setVisible(showProgressBarSetting_);
  timeCurrentLabel_->setVisible(showTimeLabelSetting_);
  timeDurationLabel_->setVisible(showTimeLabelSetting_);
  panelToggleButton_->setText(showRemote_ ? QStringLiteral("›") : QStringLiteral("‹"));
  updateOverlayPositions();
}

void MainWindow::setRemoteVisible(bool visible) {
  remoteScroll_->setVisible(visible);
  toggleRailSpacer_->setVisible(visible);
}

void MainWindow::updateOverlayPositions() {
  auto* central = centralWidget();
  if (!central) return;

  // panelToggleButton_ isn't layout-managed (it has to stay clickable even
  // while the panel it controls is hidden), so its position is derived from
  // the same constants that drive rootLayout instead of the panel's actual
  // geometry — cheaper than forcing a layout activation and just as exact.
  const int btnW = panelToggleButton_->width();
  const int btnH = panelToggleButton_->height();
  int btnX;
  if (showRemote_) {
    // Centered within toggleRailSpacer_'s reserved slot between video and panel.
    const int railX = central->width() - kWindowMargin - kPanelWidth - kLayoutSpacing - kToggleRailWidth;
    btnX = railX + (kToggleRailWidth - btnW) / 2;
  } else {
    // No rail reserved — the video reclaims that width — so the button just
    // hugs the window's right margin, only lightly overlapping the video's
    // own edge (it doesn't fit inside the margin alone), instead of sitting
    // deep inside it like before.
    btnX = central->width() - btnW - kWindowMargin / 4;
  }
  // Vertically centered on the video's row: mainArea spans the same height
  // as central here (the toggle rail/panel columns beside it don't add
  // margins of their own), so central's own vertical center lines up with
  // it, progress row or not.
  const int btnY = central->height() / 2 - btnH / 2;
  panelToggleButton_->setGeometry(btnX, btnY, btnW, btnH);
  panelToggleButton_->raise();
}

void MainWindow::showDiscStatus() {
  using Kind = vcd::PbcEngine::State::Kind;
  const vcd::LoadedDisc* disc = session_->disc();
  if (!disc) {
    remote_->setStatus(QStringLiteral("—"));
    return;
  }
  if (session_->isLookingForDisc()) {
    remote_->setStatus(tr("Reading the disc in %1…").arg(session_->source()));
    return;
  }
  QString status;
  switch (static_cast<Kind>(discState_)) {
    case Kind::Loading: {
      const auto chapters = static_cast<int>(disc->entriesFile.entries.size());
      status = discHasPbc_ ? tr("PBC active · %1 chapters").arg(chapters)
                           : tr("Sequential playback · %1 chapters").arg(chapters);
      break;
    }
    case Kind::End:
      status = tr("End of disc");
      break;
    case Kind::Menu:
      status = tr("Menu — choose %1–%2 with the number keys").arg(firstChoice_).arg(firstChoice_ + choiceCount_ - 1);
      break;
    case Kind::Stopped:
      status = itemUnreadable_ ? tr("Stopped: the disc can't be read") : tr("Stopped");
      break;
    case Kind::Playing:
      status = tr("Playing");
      break;
  }
  if (itemUnreadable_ &&
      (discState_ == static_cast<int>(Kind::Menu) || discState_ == static_cast<int>(Kind::Playing))) {
    status += QLatin1Char('\n') + tr("Its picture can't be read from the disc.");
  } else if (itemUnreadable_ && discState_ == static_cast<int>(Kind::End)) {
    status += QLatin1Char('\n') + tr("The last item can't be read from the disc.");
  }
  remote_->setDiscInfo(currentDiscTitle_, status);
}

void MainWindow::updateSleepInhibitor() { sleepInhibitor_->setActive(!playerIdle_ || session_->isWaiting()); }

void MainWindow::updateWindowTitle() {
  const QString suffix = currentDiscName_.isEmpty() ? tr("No disc") : currentDiscName_;
  setWindowTitle(QStringLiteral("VCD Player - %1").arg(suffix));
}

void MainWindow::onMpvPropertyChanged(const QString& name, const QVariant& value) {
  if (name == "time-pos") {
    if (seekDragging_) return;
    const double seconds = value.toDouble();
    timeCurrentLabel_->setText(formatTime(seconds));
    if (lastDuration_ > 0) {
      const QSignalBlocker blocker(seekBar_);
      seekBar_->setValue(static_cast<int>(std::round((seconds / lastDuration_) * kSeekBarMax)));
    }
  } else if (name == "duration") {
    lastDuration_ = value.toDouble();
    timeDurationLabel_->setText(formatTime(lastDuration_));
    updateMpris();
  } else if (name == "pause") {
    updateMpris();
  } else if (name == "core-idle") {
    playerIdle_ = value.toBool();
    updateSleepInhibitor();
  } else if (name == "volume") {
    remote_->setVolume(value.toInt());
    updateMpris();
  } else if (name == "mute") {
    const bool muted = value.toBool();
    remote_->setMuted(muted);
    if (muteAction_) muteAction_->setChecked(muted);
  }
}

void MainWindow::setupMpris() {
#ifdef VCDPLAYER_HAVE_MPRIS
  mpris_ = new Mpris(this);
  mpris_->positionSeconds = [this]() { return player_->getProperty("time-pos").toDouble(); };
  connect(mpris_, &Mpris::raiseRequested, this, [this]() {
    setWindowState(windowState() & ~Qt::WindowMinimized);
    raise();
    activateWindow();
  });
  connect(mpris_, &Mpris::quitRequested, this, &MainWindow::close);
  connect(mpris_, &Mpris::playRequested, this, [this]() { sendRemoteButton(vcd::RemoteButton::Play); });
  connect(mpris_, &Mpris::pauseRequested, this, [this]() { sendRemoteButton(vcd::RemoteButton::Pause); });
  connect(mpris_, &Mpris::playPauseRequested, this, &MainWindow::togglePlayPause);
  connect(mpris_, &Mpris::stopRequested, this, [this]() { sendRemoteButton(vcd::RemoteButton::Stop); });
  connect(mpris_, &Mpris::nextRequested, this, [this]() { sendRemoteButton(vcd::RemoteButton::Next); });
  connect(mpris_, &Mpris::previousRequested, this, [this]() { sendRemoteButton(vcd::RemoteButton::Prev); });
  auto seekTo = [this](double seconds) {
    if (lastDuration_ <= 0) return;
    seconds = std::clamp(seconds, 0.0, lastDuration_);
    player_->command({"seek", QString::number(seconds, 'f', 3), "absolute"});
  };
  // Clients count on from the last position they know of, so they have to be
  // told of every jump, also those made here.
  connect(player_, &MpvPlayer::playbackRestarted, mpris_,
          [this]() { emit mpris_->seeked(static_cast<qlonglong>(mpris_->positionSeconds() * 1e6)); });
  connect(mpris_, &Mpris::seekRequested, this,
          [this, seekTo](double offset) { seekTo(player_->getProperty("time-pos").toDouble() + offset); });
  connect(mpris_, &Mpris::setPositionRequested, this, seekTo);
  connect(mpris_, &Mpris::volumeRequested, this,
          [this](double v) { player_->setPropertyDouble("volume", std::clamp(v, 0.0, 1.0) * 100.0); });
#endif
}

void MainWindow::updateMpris() {
#ifdef VCDPLAYER_HAVE_MPRIS
  if (!mpris_) return;
  using Kind = vcd::PbcEngine::State::Kind;
  const vcd::LoadedDisc* disc = session_->disc();
  QString status = QStringLiteral("Stopped");
  if (disc && (discState_ == static_cast<int>(Kind::Playing) || discState_ == static_cast<int>(Kind::Menu))) {
    const bool paused = player_->getProperty("pause").toBool() && !session_->isWaiting();
    status = paused ? QStringLiteral("Paused") : QStringLiteral("Playing");
  }
  mpris_->setPlaybackStatus(status);
  mpris_->setMetadata(disc ? currentDiscTitle_ : QString(),
                      disc ? QString::fromStdString(disc->info.album).trimmed() : QString(), lastDuration_);
  mpris_->setVolume(player_->getProperty("volume").toDouble() / 100.0);
#endif
}

void MainWindow::closeEvent(QCloseEvent* event) {
  saveResumePoint();
  saveWindowGeometry();
  QSettings().setValue(QStringLiteral("volume"), player_->getProperty("volume").toDouble());
  QMainWindow::closeEvent(event);
}

void MainWindow::saveWindowGeometry() {
  if (isFullScreen()) return;
  QSettings().setValue(QStringLiteral("window/geometry"), saveGeometry());
}

void MainWindow::resizeEvent(QResizeEvent* event) {
  QMainWindow::resizeEvent(event);
  updateOverlayPositions();
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
  // Qt reports numeric-keypad keys with Qt::KeypadModifier set even though
  // they're otherwise plain digit/arrow/+−keys (e.g. Numpad "5" is Key_5 +
  // KeypadModifier): masking it out of the comparison is what makes the
  // keypad work as a second set of remote-control keys, not just the keys
  // above the letters.
  const Qt::KeyboardModifiers modifiers = event->modifiers() & ~Qt::KeypadModifier;
  const bool noModifier = modifiers == Qt::NoModifier;
  // Zoom goes in steps, so its keys can be held down. Not the remote's: one
  // held a little long would choose again in the menu that the first choice
  // led to.
  if (noModifier && (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal))
    return applyZoom(ZoomDirection::In);
  if (noModifier && event->key() == Qt::Key_Minus) return applyZoom(ZoomDirection::Out);
  if (event->isAutoRepeat()) return QMainWindow::keyPressEvent(event);
  // With Shift as well: that's how a French keyboard types digits.
  if ((noModifier || modifiers == Qt::ShiftModifier) && event->key() >= Qt::Key_0 && event->key() <= Qt::Key_9) {
    sendRemoteButton(vcd::RemoteButton::Number, event->key() - Qt::Key_0);
    return;
  }
  if (noModifier && event->key() == Qt::Key_Left) return sendRemoteButton(vcd::RemoteButton::Prev);
  if (noModifier && event->key() == Qt::Key_Right) return sendRemoteButton(vcd::RemoteButton::Next);
  if (noModifier && (event->key() == Qt::Key_Up || event->key() == Qt::Key_Backspace))
    return sendRemoteButton(vcd::RemoteButton::Return);
  if (event->key() == Qt::Key_Escape && isFullScreen()) return toggleFullscreen();
  // Keyboard media keys while the window has focus (desktops that grab
  // them globally go through MPRIS instead, see setupMpris()).
  switch (event->key()) {
    case Qt::Key_MediaPlay:
      return sendRemoteButton(vcd::RemoteButton::Play);
    case Qt::Key_MediaPause:
      return sendRemoteButton(vcd::RemoteButton::Pause);
    case Qt::Key_MediaTogglePlayPause:
      return togglePlayPause();
    case Qt::Key_MediaStop:
      return sendRemoteButton(vcd::RemoteButton::Stop);
    case Qt::Key_MediaNext:
      return sendRemoteButton(vcd::RemoteButton::Next);
    case Qt::Key_MediaPrevious:
      return sendRemoteButton(vcd::RemoteButton::Prev);
    default:
      break;
  }
  QMainWindow::keyPressEvent(event);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
  if (event->mimeData()->hasUrls()) {
    for (const QUrl& url : event->mimeData()->urls()) {
      if (url.isLocalFile() && url.toLocalFile().endsWith(".cue", Qt::CaseInsensitive)) {
        event->acceptProposedAction();
        return;
      }
    }
  }
}

void MainWindow::dropEvent(QDropEvent* event) {
  for (const QUrl& url : event->mimeData()->urls()) {
    if (url.isLocalFile() && url.toLocalFile().endsWith(".cue", Qt::CaseInsensitive)) {
      // Not right here: a disc may open with a question, and the program
      // that it was dragged from waits for the drop to be over.
      QMetaObject::invokeMethod(this, [this, path = url.toLocalFile()]() { openDiscPath(path); }, Qt::QueuedConnection);
      return;
    }
  }
}
