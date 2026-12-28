// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.
#include "gui/config_dialog/toggle_switch.h"

#include <QApplication>
#include <QPainter>
#include <QPalette>

namespace mozc::gui {

ToggleSwitch::ToggleSwitch(QWidget* parent) : QCheckBox(parent) {
  setFocusPolicy(Qt::StrongFocus);
  setCursor(Qt::PointingHandCursor);
  setFixedSize(sizeHint());
  setAttribute(Qt::WA_MacShowFocusRect, false);
}

bool ToggleSwitch::hitButton(const QPoint& position) const {
  return rect().contains(position);
}

void ToggleSwitch::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  const bool dark = QApplication::palette().color(QPalette::Window).lightness() < 128;
  const QColor track = isChecked() ? QColor(dark ? "#e08a1a" : "#d07000")
                                   : QColor(dark ? "#6a645e" : "#b9b4ad");
  p.setOpacity(!isEnabled() ? 0.45 : isDown() ? 0.8 : 1.0);
  p.setPen(Qt::NoPen);
  p.setBrush(track);
  p.drawRoundedRect(QRectF(3, 3, 42, 25), 12.5, 12.5);
  p.setBrush(Qt::white);
  p.drawEllipse(QRectF(isChecked() ? 22 : 5, 5, 21, 21));
  if (hasFocus()) {
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(dark ? "#ffc874" : "#9a4e00"), 2));
    p.drawRoundedRect(QRectF(1, 1, 46, 29), 14.5, 14.5);
  }
}

}  // namespace mozc::gui
