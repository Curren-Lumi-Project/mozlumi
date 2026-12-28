// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.
#ifndef MOZC_GUI_CONFIG_DIALOG_TOGGLE_SWITCH_H_
#define MOZC_GUI_CONFIG_DIALOG_TOGGLE_SWITCH_H_

#include <QCheckBox>

namespace mozc::gui {

// Keep Qt's checkable state, keyboard handling and accessibility interface.
class ToggleSwitch final : public QCheckBox {
 public:
  explicit ToggleSwitch(QWidget* parent = nullptr);
  ToggleSwitch(const QString& text, QWidget* parent) : ToggleSwitch(parent) {
    setText(text);
  }
  QSize sizeHint() const override { return {48, 31}; }
  QSize minimumSizeHint() const override { return sizeHint(); }

 protected:
  bool hitButton(const QPoint& position) const override;
  void paintEvent(QPaintEvent*) override;
};

}  // namespace mozc::gui
#endif  // MOZC_GUI_CONFIG_DIALOG_TOGGLE_SWITCH_H_
