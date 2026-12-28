// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.
#ifndef MOZC_GUI_CONFIG_DIALOG_SETTINGS_LAYOUT_H_
#define MOZC_GUI_CONFIG_DIALOG_SETTINGS_LAYOUT_H_

#include <QObject>
#include <QString>

class QCheckBox;
class QComboBox;
class QDialog;
class QLabel;
class QListWidget;
class QStackedWidget;
class QVBoxLayout;
class QWidget;
namespace Ui { class ConfigDialog; }

namespace mozc::gui {

// Widgets and their signal connections stay owned by the dialog. This object
// only arranges them, it does not own a second copy of the configuration.
class SettingsLayout final : public QObject {
 public:
  SettingsLayout(QDialog* dialog, Ui::ConfigDialog& ui);
  void Refresh();
  void OpenAbout();

 private:
  bool eventFilter(QObject* source, QEvent* event) override;
  void ApplyTheme();
  void AddPage(const char* id, const QString& title, QWidget* content);
  QVBoxLayout* Page(const char* id, const QString& title,
                    QStackedWidget* section = nullptr);
  QWidget* Control(const char* name) const;
  void Typing();
  void AI();
  void DescribePlacement();
  void Input();
  void Prediction();
  void Dictionaries();
  void Keys();
  void Appearance();
  void Other();
  void About();

  QDialog* dialog_;
  Ui::ConfigDialog& ui_;
  QListWidget* nav_;
  QStackedWidget* stack_;
  QComboBox* punctuation_;
  QComboBox* placement_;
  QLabel* position_hint_;
  QCheckBox* learning_;
  QCheckBox* predictions_;
  QWidget* convert_marks_;
  QWidget* commit_marks_;
  bool dark_ = false;
};

}  // namespace mozc::gui
#endif  // MOZC_GUI_CONFIG_DIALOG_SETTINGS_LAYOUT_H_
