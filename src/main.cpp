#include <QAction>
#include <QApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QSize>
#include <clocale>
#include <cstdio>

#include "ui/MainWindow.h"

namespace {

// stderr is fully buffered when it isn't a terminal (e.g. redirected to a
// file for debugging): without an explicit flush, log lines stay trapped
// in the buffer if the process is terminated abruptly. Useful because,
// since the app has no console subsystem of its own (VCDPlayer WIN32 in
// CMakeLists.txt), qDebug()/qWarning() would otherwise be invisible unless
// explicitly redirected while diagnosing an issue.
void FlushingMessageHandler(QtMsgType, const QMessageLogContext&, const QString& msg) {
  std::fprintf(stderr, "%s\n", msg.toLocal8Bit().constData());
  std::fflush(stderr);
}

// Loads every pre-rendered resolution (see resources.qrc / img/icon/) into
// one QIcon, instead of a single large image Qt would have to downscale on
// the fly: window/taskbar/Alt-Tab each pick whichever size renders sharpest.
QIcon AppIcon() {
  QIcon icon;
  for (int size : {16, 32, 48, 64, 128, 256, 512}) {
    icon.addFile(QStringLiteral(":/icons/icon-%1.png").arg(size), QSize(size, size));
  }
  return icon;
}

// X11 has a key that's held down released and pressed again each time it
// repeats. Qt looks whether a press comes right after the release, but often
// too early to see it, and takes the repeat for a new press: a number held a
// little long chose again in the next menu. The two carry the very same time,
// in milliseconds, which no finger can do: this has them taken for what they
// are.
class MissedRepeats : public QObject {
 public:
  using QObject::QObject;

  bool eventFilter(QObject* receiver, QEvent* event) override {
    switch (event->type()) {
      case QEvent::KeyRelease: {
        const auto* key = static_cast<QKeyEvent*>(event);
        releasedKey_ = key->nativeScanCode();
        releasedAt_ = key->timestamp();
        break;
      }
      case QEvent::ShortcutOverride:  // comes before a press, to look for its shortcut
        missed_ = isMissed(*static_cast<QKeyEvent*>(event));
        break;
      case QEvent::Shortcut: {
        const auto* action = qobject_cast<QAction*>(receiver);
        return missed_ && action && !action->autoRepeat();
      }
      case QEvent::KeyPress: {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (!isMissed(*key)) break;
        QKeyEvent repeat(QEvent::KeyPress, key->key(), key->modifiers(), key->nativeScanCode(), key->nativeVirtualKey(),
                         key->nativeModifiers(), key->text(), true, static_cast<quint16>(key->count()));
        repeat.setTimestamp(key->timestamp());
        QCoreApplication::sendEvent(receiver, &repeat);
        event->setAccepted(repeat.isAccepted());
        return true;
      }
      default:
        break;
    }
    return QObject::eventFilter(receiver, event);
  }

 private:
  bool isMissed(const QKeyEvent& key) const {
    return !key.isAutoRepeat() && releasedAt_ != 0 && key.timestamp() == releasedAt_ &&
           key.nativeScanCode() == releasedKey_;
  }

  quint32 releasedKey_ = 0;
  quint64 releasedAt_ = 0;
  bool missed_ = false;
};

}  // namespace

int main(int argc, char** argv) {
  qInstallMessageHandler(FlushingMessageHandler);

  QApplication app(argc, argv);
  // On Unix, QApplication's constructor calls setlocale(LC_ALL, ""), which
  // on any system whose locale uses a decimal comma (it_IT, de_DE, ...)
  // makes mpv_create() refuse to run ("Non-C locale detected"): libmpv
  // parses floating-point option values with the C library and requires
  // LC_NUMERIC to be "C". Must come after QApplication (which would undo
  // it) and before MainWindow creates the player. Qt's own number
  // formatting goes through QLocale, not the C locale, so the UI is
  // unaffected.
  std::setlocale(LC_NUMERIC, "C");
  app.setApplicationName("VCD Player");
  app.setApplicationVersion(QStringLiteral(VCDPLAYER_VERSION));
  app.setOrganizationName("VCD Player");
  app.setWindowIcon(AppIcon());
  // The name of the .desktop file (packaging/linux/), which is how a Linux
  // desktop knows the window for the program it has an icon and an entry for.
  app.setDesktopFileName("io.github.anto294.VCDPlayer");

  MissedRepeats missedRepeats;
  if (QGuiApplication::platformName() == QLatin1String("xcb")) app.installEventFilter(&missedRepeats);

  MainWindow window;
  window.show();

  // Enables `VCDPlayer path/to/disc.cue`: double-click on an associated
  // .cue, "open with", drag&drop onto the executable, or the command line.
  // arguments() rather than argv: on Windows it comes from the UTF-16
  // command line, so paths outside the ANSI code page survive.
  const QStringList args = QCoreApplication::arguments();
  if (args.size() > 1) {
    QMetaObject::invokeMethod(
        &window, [&window, path = args.at(1)]() { window.openDiscPath(path); }, Qt::QueuedConnection);
  }

  return app.exec();
}
