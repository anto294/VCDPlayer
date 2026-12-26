#include "SleepInhibitor.h"

#if defined(Q_OS_WIN)
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#else
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QVariantMap>
#endif

namespace {

constexpr int kReleaseDelayMs = 5000;

#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
const char* const kReason = "Playing a Video CD";
#endif

}  // namespace

SleepInhibitor::SleepInhibitor(QObject* parent) : QObject(parent) {
  releaseDelay_.setSingleShot(true);
  releaseDelay_.setInterval(kReleaseDelayMs);
  connect(&releaseDelay_, &QTimer::timeout, this, &SleepInhibitor::release);
}

SleepInhibitor::~SleepInhibitor() { release(); }

void SleepInhibitor::setActive(bool active) {
  if (active == active_) return;
  active_ = active;
  if (active) {
    releaseDelay_.stop();
    if (!held_) acquire();
  } else {
    releaseDelay_.start();
  }
}

#if defined(Q_OS_WIN)

void SleepInhibitor::acquire() {
  SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
  held_ = true;
}

void SleepInhibitor::release() {
  if (!held_) return;
  SetThreadExecutionState(ES_CONTINUOUS);
  held_ = false;
}

#elif defined(Q_OS_MACOS)

void SleepInhibitor::acquire() {
  IOPMAssertionID id = 0;
  if (IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleDisplaySleep, kIOPMAssertionLevelOn,
                                  CFSTR("Playing a Video CD"), &id) == kIOReturnSuccess) {
    assertionId_ = id;
    held_ = true;
  }
}

void SleepInhibitor::release() {
  if (!held_) return;
  IOPMAssertionRelease(assertionId_);
  assertionId_ = 0;
  held_ = false;
}

#else

void SleepInhibitor::acquire() {
  wanted_ = true;
  if (asking_ || !QDBusConnection::sessionBus().isConnected()) return;
  asking_ = true;
  QDBusMessage call = QDBusMessage::createMethodCall(
      QStringLiteral("org.freedesktop.ScreenSaver"), QStringLiteral("/org/freedesktop/ScreenSaver"),
      QStringLiteral("org.freedesktop.ScreenSaver"), QStringLiteral("Inhibit"));
  call << QStringLiteral("VCD Player") << QString::fromLatin1(kReason);
  auto* watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call), this);
  connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
    watcher->deleteLater();
    const QDBusPendingReply<uint> cookie = *watcher;
    if (cookie.isError()) {
      acquireFromPortal();
      return;
    }
    screenSaverCookie_ = cookie.value();
    onAcquired();
  });
}

void SleepInhibitor::acquireFromPortal() {
  // No ScreenSaver service (GNOME, sandboxes): the portal. flags 8 = idle.
  QDBusMessage call = QDBusMessage::createMethodCall(
      QStringLiteral("org.freedesktop.portal.Desktop"), QStringLiteral("/org/freedesktop/portal/desktop"),
      QStringLiteral("org.freedesktop.portal.Inhibit"), QStringLiteral("Inhibit"));
  call << QString() << uint{8} << QVariantMap{{QStringLiteral("reason"), QString::fromLatin1(kReason)}};
  auto* watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call), this);
  connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
    watcher->deleteLater();
    const QDBusPendingReply<QDBusObjectPath> request = *watcher;
    if (request.isError()) {
      asking_ = false;  // neither: it's asked again the next time something plays
      return;
    }
    portalRequest_ = request.value().path();
    onAcquired();
  });
}

void SleepInhibitor::onAcquired() {
  asking_ = false;
  held_ = true;
  if (!wanted_) release();
}

void SleepInhibitor::release() {
  wanted_ = false;
  if (!held_) return;
  held_ = false;
  QDBusConnection bus = QDBusConnection::sessionBus();
  if (!portalRequest_.isEmpty()) {
    bus.send(QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.portal.Desktop"), portalRequest_,
                                            QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Close")));
    portalRequest_.clear();
    return;
  }
  QDBusMessage call = QDBusMessage::createMethodCall(
      QStringLiteral("org.freedesktop.ScreenSaver"), QStringLiteral("/org/freedesktop/ScreenSaver"),
      QStringLiteral("org.freedesktop.ScreenSaver"), QStringLiteral("UnInhibit"));
  call << screenSaverCookie_;
  bus.send(call);
  screenSaverCookie_ = 0;
}

#endif
