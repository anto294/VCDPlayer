#include "VideoWidget.h"

#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QPainter>

#include "../mpv/MpvPlayer.h"

VideoWidget::VideoWidget(MpvPlayer* player, QWidget* parent) : QWidget(parent), player_(player) {
  setAttribute(Qt::WA_OpaquePaintEvent);
  connect(player_, &MpvPlayer::videoRedrawNeeded, this, QOverload<>::of(&QWidget::update));
  // Neither backend needs this widget's own GL context (the OpenGL one
  // uses a private offscreen context), so the render context can be
  // created right away.
  player_->initRenderContext();
}

void VideoWidget::paintEvent(QPaintEvent*) {
  // As many pixels as the screen has for the widget, which changes with its
  // size and with the screen's scale: on being moved to another one, say.
  const qreal dpr = devicePixelRatioF();
  const QSize pixels = size() * dpr;
  if (frame_.size() != pixels || frame_.devicePixelRatio() != dpr) {
    frame_ = QImage(pixels, QImage::Format_RGB32);
    frame_.setDevicePixelRatio(dpr);
    frame_.fill(Qt::black);
  }

  QPainter painter(this);
  if (frame_.isNull() || !player_->hasVideo()) {
    painter.fillRect(rect(), Qt::black);
    return;
  }
  player_->render(frame_.bits(), frame_.width(), frame_.height(), static_cast<size_t>(frame_.bytesPerLine()));
  painter.drawImage(0, 0, frame_);
}

void VideoWidget::mouseDoubleClickEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton) emit doubleClicked();
}

void VideoWidget::contextMenuEvent(QContextMenuEvent* event) { emit rightClicked(event->globalPos()); }
