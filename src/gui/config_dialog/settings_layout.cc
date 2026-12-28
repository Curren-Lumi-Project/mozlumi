// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.
#include "gui/config_dialog/settings_layout.h"

#include <algorithm>
#include <initializer_list>

#include <QApplication>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QStackedWidget>
#include <QToolButton>
#include <QTabWidget>
#include <QVBoxLayout>

#include "gui/about_dialog/about_details.h"
#include "gui/base/util.h"
#include "gui/config_dialog/toggle_switch.h"
#include "gui/config_dialog/ui_config_dialog.h"

namespace mozc::gui {
namespace {
using Config = config::Config;
constexpr Config::AiAutoFirstStrength kStrength[] = {
    Config::AI_AUTO_FIRST_WEAK, Config::AI_AUTO_FIRST_NORMAL,
    Config::AI_AUTO_FIRST_STRONG};

QString Text(const char* en, const char* ja) {
  const QString existing = QCoreApplication::translate("ConfigDialog", en);
  if (existing != QString::fromUtf8(en)) return existing;
  return QString::fromUtf8(QLocale().language() == QLocale::Japanese ? ja : en);
}

QPixmap CategoryIcon(const QString& id, const QColor& ink) {
  QPixmap pix(48, 48);
  pix.fill(Qt::transparent);
  QPainter p(&pix);
  p.setRenderHint(QPainter::Antialiasing);
  p.scale(2, 2);
  p.setPen(QPen(ink, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  if (id == "typing") {
    p.drawLine(12, 20, 21, 20);
    p.drawPolygon(QPolygonF{{3, 20}, {4, 15}, {17, 2}, {21, 6}, {8, 19}});
    p.drawLine(14, 5, 18, 9);
  } else if (id == "ai") {
    p.drawPolygon(QPolygonF{{12, 1}, {15, 9}, {22, 12}, {15, 15}, {12, 23},
                            {9, 15}, {2, 12}, {9, 9}});
  } else if (id == "input") {
    p.drawRoundedRect(QRectF(2, 5, 20, 14), 2, 2);
    for (int x : {6, 10, 14, 18}) p.drawPoint(x, 10);
    p.drawLine(8, 15, 16, 15);
  } else if (id == "prediction") {
    p.drawArc(QRectF(3, 3, 18, 18), 155*16, 315*16);
    p.drawPolyline(QPolygonF{{3, 4}, {3, 9}, {8, 9}});
    p.drawPolyline(QPolygonF{{12, 7}, {12, 12}, {16, 14}});
  } else if (id == "dictionary") {
    p.drawRoundedRect(QRectF(4, 3, 16, 18), 2, 2);
    p.drawLine(5, 16, 20, 16);
    p.drawLine(8, 3, 8, 16);
  } else if (id == "keys") {
    for (int i : {8,16}) {
      p.drawLine(i, 5, i, 19);
      p.drawLine(5, i, 19, i);
    }
    for (int i : {5,19}) for (int j : {5,19}) p.drawEllipse(QPoint(i,j), 3, 3);
  } else if (id == "appearance") {
    QPainterPath eye;
    eye.moveTo(1, 12);
    eye.cubicTo(7, 3, 17, 3, 23, 12);
    eye.cubicTo(17, 21, 7, 21, 1, 12);
    p.drawPath(eye);
    p.drawEllipse(QPoint(12,12), 3, 3);
  } else if (id == "other") {
    for (int i : {5,12,19}) p.drawPoint(i,12);
  } else {
    p.drawEllipse(QPoint(12,12), 9, 9);
    p.drawPoint(12,8);
    p.drawLine(12,12,12,16);
  }
  p.end();
  return pix;
}

QVBoxLayout* Card(QVBoxLayout* page) {
  auto* box = new QFrame;
  box->setObjectName("settingsCard");
  auto* layout = new QVBoxLayout(box);
  layout->setContentsMargins(1,1,1,1);
  layout->setSpacing(0);
  page->addWidget(box);
  return layout;
}

void Divider(QVBoxLayout* parent) {
  auto* rule = new QFrame;
  rule->setObjectName("settingsRule");
  rule->setFixedHeight(1);
  parent->addWidget(rule);
}

QLabel* Label(const QString& text, const char* role) {
  auto* label = new QLabel(text);
  label->setTextFormat(Qt::PlainText);
  label->setObjectName(role);
  label->setWordWrap(true);
  label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  label->setContentsMargins(0, 0, 0, 2);
  return label;
}

class SwitchTitle final : public QLabel {
 public:
  SwitchTitle(const QString& title, QCheckBox* box)
      : QLabel(title), box_(box) {
    setObjectName("settingTitle");
    setWordWrap(true);
    setCursor(Qt::PointingHandCursor);
    setContentsMargins(0, 0, 0, 2);
    box->setAccessibleName(title);
    box->setText(title);
    setBuddy(box);
  }

 protected:
  void mouseReleaseEvent(QMouseEvent* e) override {
    if (e->button() == Qt::LeftButton && rect().contains(e->pos())) box_->click();
  }

 private:
  QCheckBox* box_;
};

QLabel* Row(QVBoxLayout* card, const QString& name,
            std::initializer_list<QWidget*> controls, const QString& hint = {},
            QLabel* existing_hint = nullptr, bool leading_rule = false) {
  if (card->count() || leading_rule) Divider(card);
  auto* row = new QHBoxLayout;
  row->setContentsMargins(16, 11, 16, 11);
  row->setSpacing(12);
  auto* text = new QVBoxLayout;
  text->setSpacing(2);
  auto* last = *(controls.end()-1);
  auto* toggle = qobject_cast<QCheckBox*>(last);
  QLabel* title = toggle ? new SwitchTitle(name, toggle) : Label(name, "settingTitle");
  text->addWidget(title);
  auto* desc = existing_hint ? existing_hint : Label(hint, "settingNote");
  if (!existing_hint && hint.isEmpty()) desc->hide();
  text->addWidget(desc);
  row->addLayout(text, 1);
  for (auto* widget : controls) {
    if (widget->accessibleName().isEmpty()) widget->setAccessibleName(name);
    row->addWidget(widget, 0, Qt::AlignVCenter);
  }
  card->addLayout(row);
  return desc;
}

QVBoxLayout* Fold(QVBoxLayout* card, const char* name, const QString& title) {
  if (card->count()) Divider(card);
  auto* button = new QToolButton;
  button->setObjectName(name);
  button->setProperty("disclosure", true);
  button->setCheckable(true);
  button->setArrowType(Qt::RightArrow);
  button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  button->setText(title);
  button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  button->setFixedHeight(44);
  button->setCursor(Qt::PointingHandCursor);
  card->addWidget(button);
  auto* body = new QWidget;
  auto* content = new QVBoxLayout(body);
  content->setContentsMargins(16, 4, 16, 15);
  content->setSpacing(10);
  body->hide();
  card->addWidget(body);
  QObject::connect(button, &QToolButton::toggled, body, [=](bool open) {
    button->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    body->setVisible(open);
  });
  return content;
}

// Only the indicator is custom. The combo box keeps its own input, popup,
// accessible role and keyboard behavior.
class DownArrow final : public QWidget {
 public:
  explicit DownArrow(QComboBox* combo) : QWidget(combo) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(16, 16);
    combo->installEventFilter(this);
    move(combo->width() - 25, (combo->height() - height()) / 2);
  }
  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
      move(parentWidget()->width() - 25, (parentWidget()->height() - height()) / 2);
    }
    return false;
  }
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QApplication::palette().color(QPalette::Window).lightness() < 128
                      ? QColor("#b5aea6") : QColor("#66615b"), 1.8,
                  Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(QPolygonF{{4, 6}, {8, 10}, {12, 6}});
  }
};

// Paint only the two signs. Qt still owns hit testing, acceleration,
// keyboard handling, editing and the accessible spin box.
constexpr int kStepWidth = 30;
class SpinSigns final : public QWidget {
 public:
  explicit SpinSigns(QSpinBox* spin) : QWidget(spin), spin_(spin) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    spin->installEventFilter(this);
    connect(spin, &QSpinBox::valueChanged, this, [this] { update(); });
    resize(spin->size());
  }

 protected:
  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
      resize(spin_->size());
    }
    if (event->type() == QEvent::EnabledChange ||
        event->type() == QEvent::PaletteChange) update();
    return false;
  }

  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(spin_->palette().color(QPalette::Active, QPalette::Text),
                  1.8, Qt::SolidLine, Qt::RoundCap));
    const qreal y = height() / 2.0;
    for (int i = 0; i < 2; ++i) {
      const qreal x = width() - (1.5 - i) * kStepWidth;
      const bool limit = i ? spin_->value() >= spin_->maximum()
                           : spin_->value() <= spin_->minimum();
      p.setOpacity(limit || !spin_->isEnabled() ? 0.35 : 1.0);
      p.drawLine(QPointF(x - 4.5, y), QPointF(x + 4.5, y));
      if (i) p.drawLine(QPointF(x, y - 4.5), QPointF(x, y + 4.5));
    }
  }

 private:
  QSpinBox* const spin_;
};

void StyleSpinBox(QSpinBox* spin) {
  spin->ensurePolished();
  const QFontMetrics metrics(spin->font());
  int text_width = metrics.horizontalAdvance(spin->specialValueText());
  for (int bound : {spin->minimum(), spin->maximum()}) {
    const QString text = spin->prefix() + QString::number(bound) + spin->suffix();
    text_width = std::max(text_width, metrics.horizontalAdvance(text));
  }
  spin->setFixedHeight(32);
  const int width = std::max(120, text_width + 2 * kStepWidth + 26);
  spin->setMinimumWidth(std::max(spin->minimumWidth(), width));
  new SpinSigns(spin);
}

void Combo(QComboBox* combo, int width = 190) {
  combo->setMinimumContentsLength(0);
  combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  combo->setFixedWidth(width);
  combo->setFixedHeight(32);
  new DownArrow(combo);
}

// Keep color swatches under SetColorButton's control, including when disabled.
void StyleEditorButtons(QWidget* editor) {
  for (auto* button : editor->findChildren<QPushButton*>()) {
    if (button->property("rgb").isValid()) continue;
    if (!button->property("angleSpinBox").isValid()) {
      button->setProperty("settingsAction", true);
      continue;
    }
    button->setProperty("shadowDirection", true);
    auto* angle = editor->findChild<QSpinBox*>(button->property("angleSpinBox").toString());
    auto* distance = editor->findChild<QSpinBox*>(button->property("distanceSpinBox").toString());
    if (!angle || !distance) continue;
    auto refresh = [button, angle, distance] {
      const bool active = distance->value() == 0
          ? button->property("center").toBool()
          : !button->property("center").toBool() &&
                angle->value() == button->property("angle").toInt();
      if (active == button->property("currentDirection").toBool()) return;
      button->setProperty("currentDirection", active);
      button->style()->unpolish(button);
      button->style()->polish(button);
      button->update();
    };
    QObject::connect(angle, &QSpinBox::valueChanged, button, refresh);
    QObject::connect(distance, &QSpinBox::valueChanged, button, refresh);
    refresh();
  }
}

QColor DisabledTextColor() {
  const bool dark = QApplication::palette().color(QPalette::Window).lightness() < 128;
  return QColor(dark ? "#b5aea6" : "#66615b");
}

// Apply after reparenting or repolishing the table. Qt can otherwise restore
// the previous theme's palette when the dialog stylesheet changes.
void StyleCharacterForms(CharacterFormEditor* table, const QColor& muted) {
  auto palette = table->palette();
  palette.setColor(QPalette::Disabled, QPalette::Text, muted);
  table->setPalette(palette);
}

void EditCharacterForms(QDialog* parent, CharacterFormEditor* table) {
  config::Config old;
  table->Save(&old);
  auto* home = table->parentWidget();
  QDialog dialog(parent);
  dialog.setObjectName("settingsSubdialog");
  dialog.setWindowTitle(Text("Character forms", "全角・半角"));
  auto* layout = new QVBoxLayout(&dialog);
  layout->addWidget(table);
  table->show();
  StyleCharacterForms(table, DisabledTextColor());
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  buttons->button(QDialogButtonBox::Cancel)->setText(Text("Cancel", "キャンセル"));
  buttons->button(QDialogButtonBox::Ok)->setObjectName("settingsOk");
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  layout->addWidget(buttons);
  dialog.resize(590, 450);
  if (dialog.exec() != QDialog::Accepted) table->Load(old);
  table->setParent(home);
  table->hide();
}
}  // namespace

SettingsLayout::SettingsLayout(QDialog* dialog, Ui::ConfigDialog& ui)
    : QObject(dialog), dialog_(dialog), ui_(ui),
      nav_(new QListWidget(dialog)), stack_(new QStackedWidget(dialog)) {
  // Keep the backing widgets of composite settings and platform-specific
  // fields in the form. The visible controls move into their own pages.
  ui_.settingsStorage->hide();
  ui_.centralLayout->setContentsMargins(0, 0, 0, 0);
  ui_.centralLayout->setSpacing(0);
  ui_.configDialogTabLayout->setContentsMargins(0,0,0,0);
  auto* main = new QHBoxLayout;
  main->setSpacing(0);
  nav_->setObjectName("settingsCategories");
  nav_->setFixedWidth(188);
  nav_->setIconSize(QSize(18,18));
  nav_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  nav_->setSelectionMode(QAbstractItemView::SingleSelection);
  nav_->setAccessibleName(Text("Categories", "分類"));
  stack_->setObjectName("settingsPages");
  main->addWidget(nav_);
  main->addWidget(stack_, 1);
  ui_.configDialogTabLayout->addLayout(main, 1);
  auto* footer = new QFrame(dialog);
  footer->setObjectName("settingsFooter");
  ui_.centralLayout->removeItem(ui_.footerLayout);
  footer->setLayout(ui_.footerLayout);
  ui_.footerLayout->setContentsMargins(24,12,24,12);
  ui_.footerLayout->setSpacing(10);
  ui_.centralLayout->addWidget(footer);
  ui_.centralLayout->setStretch(0,1);
  auto* ok = ui_.configDialogButtonBox->button(QDialogButtonBox::Ok);
  ok->setObjectName("settingsOk");
  ok->setText("OK");
  ok->setDefault(true);
  ui_.resetToDefaultsButton->setMinimumWidth(0);
  ui_.resetToDefaultsButton->setText(QLocale().language() == QLocale::Japanese
                                            ? QStringLiteral("初期設定に戻す")
                                            : QStringLiteral("Reset to defaults"));
  Typing();
  AI();
  Input();
  Prediction();
  Dictionaries();
  Keys();
  Appearance();
  Other();
  About();
  connect(nav_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);
  nav_->setCurrentRow(0);
  // Follow the visual reading order rather than the old form's tab order.
  QWidget* previous = nav_;
  for (int i = 0; i < stack_->count(); ++i) {
    for (auto* w : stack_->widget(i)->findChildren<QWidget*>()) {
      if (!(w->focusPolicy() & Qt::TabFocus) || w->isWindow() || w->window() != dialog) continue;
      if (w->focusProxy() || qobject_cast<QAbstractScrollArea*>(w)) continue;
      QWidget::setTabOrder(previous, w);
      previous = w;
    }
  }
  nav_->setFocus();
  Refresh();
  ApplyTheme();
  for (auto* spin : stack_->findChildren<QSpinBox*>()) StyleSpinBox(spin);
  qApp->installEventFilter(this);
  dialog->setMinimumSize(760, 470);
  const auto room = dialog->screen()->availableGeometry().size() - QSize(16, 36);
  dialog->resize(QSize(900, 700).boundedTo(room));
}

void SettingsLayout::OpenAbout() { nav_->setCurrentRow(nav_->count() - 1); }

void SettingsLayout::AddPage(const char* id, const QString& title, QWidget* page) {
  auto* item = new QListWidgetItem(title, nav_);
  item->setData(Qt::UserRole, QString::fromLatin1(id));
  item->setSizeHint(QSize(165, 38));
  page->setAccessibleName(title);
  stack_->addWidget(page);
}

QVBoxLayout* SettingsLayout::Page(const char* id, const QString& title,
                                QStackedWidget* section) {
  auto* area = new QScrollArea;
  area->setObjectName(QString::fromLatin1(id) + "Page");
  area->setFrameShape(QFrame::NoFrame);
  area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  area->setWidgetResizable(true);
  area->setAutoFillBackground(false);
  auto* content = new QWidget;
  content->setObjectName("settingsContent");
  auto* layout = new QVBoxLayout(content);
  layout->setContentsMargins(24,20,24,20);
  layout->setSpacing(14);
  layout->setAlignment(Qt::AlignTop);
  layout->addWidget(Label(title, "settingsHeading"));
  area->setWidget(content);
  if (section) {
    section->addWidget(area);
    AddPage(id, title, section);
  } else {
    AddPage(id, title, area);
  }
  return layout;
}

QWidget* SettingsLayout::Control(const char* name) const {
  auto* control = dialog_->findChild<QWidget*>(QString::fromLatin1(name));
  Q_ASSERT(control);
  return control;
}

void SettingsLayout::Typing() {
  auto* page = Page("typing", Text("Typing errors", "打ち間違い"));
  auto* card = Card(page);
  Row(card, Text("Correct romaji typing errors", "ローマ字の打ち間違いを補正する"),
      {ui_.typingCorrectionCheckBox},
      Text("Add corrected candidates for romaji input.",
           "ローマ字入力だけで使います。直した言葉は、候補に加えて出します。"));
  auto* strength = qobject_cast<QComboBox*>(Control("typoCorrectionStrengthComboBox"));
  Combo(strength, 110);
  strength->setItemText(0, Text("Weak", "控えめ"));
  strength->setItemText(1, Text("Normal", "標準"));
  strength->setItemText(2, Text("Strong", "強め"));
  Row(card, Text("Correction strength", "補正の強さ"), {strength},
      Text("Stronger correction offers more alternatives, even for correctly typed words.",
           "強めにすると直した候補が増えますが、正しく打った文にも出やすくなります。"));
  auto* learning = Control("typoLearningCheckBox");
  Row(card, Text("Learn from typing and corrections", "打ち癖と打ち直しを覚える"),
      {learning}, Text("Remember frequent corrections and retyped words for future input.",
                       "よく選ぶ直し方や、打ち直した言葉を覚えて、次から使います。"));
  auto* fold = Fold(Card(page), "typoDetails", Text("When to offer corrections", "直した候補を出す場面"));
  auto option = [&](const char* name, const QString& title) {
    auto* box = qobject_cast<QCheckBox*>(Control(name));
    box->setText(title);
    fold->addWidget(box);
  };
  option("typoSuggestionCheckBox", Text("Suggestions while typing", "入力中の予測の候補"));
  option("typoConversionCheckBox", Text("Conversion candidates (Space)", "変換（Space）の候補"));
  option("typoEnterCheckBox", Text("Correct trailing romaji on Enter", "Enter を押したとき最後に残ったローマ字を直す候補"));
  for (QWidget* w : {learning, fold->parentWidget()}) {
    w->setEnabled(ui_.typingCorrectionCheckBox->isChecked());
    connect(ui_.typingCorrectionCheckBox, &QCheckBox::toggled, w, &QWidget::setEnabled);
  }
}

void SettingsLayout::AI() {
  auto* page = Page("ai", Text("AI conversion", "AI変換"));
  auto* card = Card(page);
  Row(card, Text("Use AI conversion", "AI変換を使う"), {ui_.aiConversionCheckBox},
      ui_.aiConversionCheckBox->isEnabled()
          ? Text("Add AI candidates. AI runs entirely on this computer.",
                 "変換候補に AI の候補を追加します。AI はパソコンの中だけで動きます。")
          : Text("This CPU does not support AI.", "この PC の CPU では AI を使えません"));
  placement_ = new QComboBox;
  placement_->setObjectName("aiPlacement");
  placement_->addItems({Text("Only show second", "2 番目に出すだけ"),
                        Text("First if suitable (weak)", "合うときは 1 番目（控えめ）"),
                        Text("First if suitable (normal)", "合うときは 1 番目（ふつう）"),
                        Text("First if suitable (strong)", "合うときは 1 番目（強め）"),
                        Text("Always first", "いつも 1 番目")});
  Combo(placement_, 238);
  position_hint_ = Row(card, Text("AI candidate position", "AI の候補の出し方"), {placement_});
  connect(placement_, &QComboBox::currentIndexChanged, this, [this](int index) {
    auto* always = qobject_cast<QCheckBox*>(Control("aiCandidateFirstCheckBox"));
    auto* automatic = qobject_cast<QCheckBox*>(Control("aiCandidateAutoFirstCheckBox"));
    auto* strength = qobject_cast<QComboBox*>(Control("aiAutoFirstStrengthComboBox"));
    always->setChecked(index == 4);
    if (index != 4) automatic->setChecked(index != 0);
    if (index >= 1 && index <= 3) strength->setCurrentIndex(strength->findData(static_cast<int>(kStrength[index - 1])));
    DescribePlacement();
  });
  auto* enter = qobject_cast<QComboBox*>(Control("enterCommitCandidateComboBox"));
  Combo(enter, 238);
  enter->setItemText(0, Text("Wait for AI", "AI の判定を待って確定"));
  enter->setItemText(1, Text("Use the displayed candidate", "見えていた候補で確定"));
  auto* note = Row(card, Text("Commit on Enter", "Enter で確定する候補"), {enter});
  auto explain = [note](int mode) {
    note->setText(mode == 0
        ? Text("Wait up to 0.3 seconds for AI before committing.",
               "すぐに確定したときも、AI の答えを最大 0.3 秒待ちます。")
        : Text("For 0.3 seconds after AI changes the first candidate, Enter keeps the previous one.",
               "AI で 1 番目が入れ替わってから 0.3 秒以内は前の候補で確定します。"));
    note->show();
  };
  explain(enter->currentIndex());
  connect(enter, &QComboBox::currentIndexChanged, note, explain);
#ifdef __APPLE__
  Row(card, Text("Use text committed in other apps", "別のアプリで確定した文も使う"),
      {Control("zenzContextAcrossAppsCheckBox")},
      Text("Keep recent context in memory only. Forget it after five minutes of inactivity.",
           "直前の文の流れに合わせます。文はメモリの中だけに置き、5 分で忘れます。"));
#endif
  ui_.editZenzFeedbackButton->setText(Text("Manage...", "管理..."));
  learning_ = new ToggleSwitch;
  learning_->setObjectName("aiLearning");
  Row(card, Text("Learn from AI candidate choices", "AI の候補の選び方を覚える"),
      {ui_.editZenzFeedbackButton, learning_},
      Text("Remember choices and rejections for future conversions.",
           "選んだ候補、選ばなかった候補を覚えて、次から使います。"));
  for (auto* option : {ui_.zenzFeedbackRecordingCheckBox, ui_.zenzFeedbackReuseCheckBox,
                       ui_.zenzMozcHistoryLearningCheckBox}) {
    connect(learning_, &QCheckBox::toggled, option, &QCheckBox::setChecked);
    connect(option, &QCheckBox::toggled, this, [this] { Refresh(); });
  }
  connect(ui_.aiConversionCheckBox, &QCheckBox::toggled, this, [this] { Refresh(); });
  auto* details = Fold(Card(page), "aiDetails", Text("Advanced settings", "詳しい設定"));
  auto heading = [details](const QString& name) {
    if (details->count()) details->addSpacing(10);
    details->addWidget(Label(name, "detailHeading"));
  };
  heading(Text("Context for AI", "AI に伝えること"));
  auto* fields = new QGridLayout;
  fields->setHorizontalSpacing(12);
  fields->setVerticalSpacing(4);
  fields->setColumnStretch(0, 1);
  fields->setColumnStretch(1, 1);
  auto field = [fields](int i, const QString& name, QLineEdit* edit) {
    auto* label = Label(name, "settingNote");
    label->setBuddy(edit);
    edit->setAccessibleName(name);
    fields->addWidget(label, (i / 2) * 2, i % 2);
    fields->addWidget(edit, (i / 2) * 2 + 1, i % 2);
  };
  field(0, Text("Profile", "プロファイル"), ui_.zenzLiveCorrectionProfileLineEdit);
  field(1, Text("Topic", "トピック"), ui_.zenzLiveCorrectionTopicLineEdit);
  field(2, Text("Style", "スタイル"), ui_.zenzLiveCorrectionStyleLineEdit);
  field(3, Text("Settings", "設定"), ui_.zenzLiveCorrectionSettingsLineEdit);
  details->addLayout(fields);

  auto option = [details](QCheckBox* box, const QString& name,
                          std::initializer_list<QSpinBox*> spins = {}) {
    box->setText(name);
    if (!spins.size()) {
      details->addWidget(box);
      return;
    }
    box->setMinimumHeight(32);
    auto* row = new QFormLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setHorizontalSpacing(12);
    row->setVerticalSpacing(6);
    row->setRowWrapPolicy(QFormLayout::WrapLongRows);
    row->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    row->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto* numbers = new QHBoxLayout;
    numbers->setSpacing(12);
    numbers->addStretch();
    for (auto* spin : spins) {
      spin->setMinimumWidth(160);
      numbers->addWidget(spin);
    }
    row->addRow(box, numbers);
    details->addLayout(row);
  };
  auto* following = ui_.zenzLiveCorrectionRightContextLengthSpinBox;
  following->setAccessibleName(Text("Characters to read after the cursor", "カーソルより後ろを見る文字数"));
  following->setSuffix(Text(" chars", " 文字"));
  following->setSpecialValueText(Text("Off", "使わない"));
  option(ui_.zenzLiveCorrectionRightContextCheckBox,
         Text("Use text after the cursor", "カーソルより後ろの文も見る"), {following});

  heading(Text("AI results to exclude", "使わない AI の答え"));
  option(ui_.zenzSuppressEmojiChangesCheckBox,
         Text("Limit AI emoji conversion", "AI による絵文字変換を抑える"));
  option(ui_.zenzStrictReadingPreservationCheckBox,
         Text("Require an exact reading match (experimental)", "読みが少しでも違う答えは使わない（実験的）"));

  heading(Text("Learning", "覚え方"));
  option(ui_.zenzFeedbackRecordingCheckBox,
         Text("Record accepted and rejected AI corrections", "AI の補正の採用・却下を記録する"));
  option(ui_.zenzFeedbackReuseCheckBox,
         Text("Automatically use these records for conversion", "記録を変換に自動で使う"));
  option(ui_.zenzMozcHistoryLearningCheckBox,
         Text("Also save committed AI corrections in conversion history",
              "確定した AI の補正を、いつもの変換履歴にも覚えさせる"));
  auto* count = ui_.zenzFeedbackAutoBlockRejectThresholdSpinBox;
  auto* rate = ui_.zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox;
  count->setAccessibleName(Text("Rejections before blocking", "自動で止めるまでの回数"));
  rate->setAccessibleName(Text("Rejection rate for blocking", "自動で止める却下の割合"));
  count->setSuffix(Text(" or more", " 回以上"));
  rate->setSuffix(Text(" % or more", " % 以上"));
  option(ui_.zenzFeedbackAutoBlockCheckBox,
         Text("Automatically block rejected corrections", "選ばれない補正を自動で止める"),
         {count, rate});
  auto* length = ui_.zenzFeedbackMinKeyLengthSpinBox;
  length->setAccessibleName(Text("Minimum reading length to use records", "記録を使う最小の読みの文字数"));
  length->setSuffix(Text(" chars min.", " 文字以上"));
  option(ui_.zenzFeedbackMinKeyLengthCheckBox,
         Text("Skip records for short readings", "短い読みでは記録を使わない"), {length});
}

void SettingsLayout::Input() {
  auto* page = Page("input", Text("Input", "入力"));
  auto* card = Card(page);
  Combo(ui_.inputModeComboBox, 216);
  Row(card, Text("Input method", "入力方式"), {ui_.inputModeComboBox});
  Combo(ui_.punctuationsSettingComboBox, 102);
  Combo(ui_.symbolsSettingComboBox, 102);
  Row(card, Text("Punctuation and symbols", "句読点・記号"),
      {ui_.punctuationsSettingComboBox, ui_.symbolsSettingComboBox});
  punctuation_ = new QComboBox;
  punctuation_->setObjectName("punctuationAction");
  punctuation_->addItems({Text("Do nothing", "何もしない"), Text("Convert", "変換する"),
                          Text("Commit as typed", "そのまま確定する")});
  Combo(punctuation_, 216);
  Row(card, Text("When typing punctuation", "句読点を打ったとき"), {punctuation_},
      Text("Convert or commit the text so far when you type punctuation.",
           "「、」「。」などを打つと、そこまでの文を変換したり確定したりできます。"));
  auto marks = [card](std::initializer_list<QCheckBox*> boxes, int cols) {
    auto* body = new QWidget;
    auto* grid = new QGridLayout(body);
    grid->setContentsMargins(16, 0, 16, 12);
    int i = 0;
    for (auto* box : boxes) {
      grid->addWidget(box, i / cols, i % cols);
      ++i;
    }
    card->addWidget(body);
    return body;
  };
  convert_marks_ = marks({ui_.kutenCheckBox, ui_.toutenCheckBox, ui_.questionMarkCheckBox,
                          ui_.exclamationMarkCheckBox}, 4);
  commit_marks_ = marks({ui_.directCommitKutenCheckBox, ui_.directCommitToutenCheckBox,
                         ui_.directCommitQuestionMarkCheckBox, ui_.directCommitExclamationMarkCheckBox,
                         ui_.directCommitOpenParenthesisCheckBox, ui_.directCommitCloseParenthesisCheckBox,
                         ui_.directCommitOpenBracketCheckBox, ui_.directCommitCloseBracketCheckBox,
                         ui_.directCommitMiddleDotCheckBox}, 5);
  connect(punctuation_, &QComboBox::currentIndexChanged, this, [this](int mode) {
    ui_.useAutoConversion->setChecked(mode == 1);
    ui_.useDirectCommit->setChecked(mode == 2);
    Refresh();
  });
  card = Card(page);
  Combo(ui_.spaceCharacterFormComboBox, 216);
  Row(card, Text("Space", "スペースの入力"), {ui_.spaceCharacterFormComboBox});
  Combo(ui_.numpadCharacterFormComboBox, 216);
  Row(card, Text("Numeric keypad", "テンキーからの入力"), {ui_.numpadCharacterFormComboBox});
#ifdef __APPLE__
  Combo(ui_.yenSignComboBox, 216);
  Row(card, Text("Yen key", "¥キーで入力する文字"), {ui_.yenSignComboBox});
#endif
  auto* edit = new QPushButton(Text("Edit...", "編集..."));
  edit->setObjectName("editCharacterForms");
  Row(card, Text("Character width", "全角・半角"), {edit},
      Text("Choose the width for katakana, letters, digits and symbols separately.",
           "カタカナ、英字、数字、記号ごとに決めます。"));
  connect(edit, &QPushButton::clicked, this, [this] {
    EditCharacterForms(dialog_, ui_.characterFormEditor);
  });
  card = Card(page);
  Combo(ui_.shiftKeyModeSwitchComboBox, 216);
  Row(card, Text("Switch input with Shift", "シフトキーでの入力切替"), {ui_.shiftKeyModeSwitchComboBox});
  Row(card, Text("Automatic alphanumeric mode", "自動英数変換"), {ui_.autoSwitchCompositionMode});
#ifdef __APPLE__
  Row(card, Text("Always use the Japanese layout for Japanese input", "日本語入力では常に日本語キー配列を使う"), {ui_.useJapaneseLayout});
#endif
}

void SettingsLayout::Prediction() {
  auto* page = Page("prediction", Text("Predict & learn", "予測と学習"));
  auto* card = Card(page);
  predictions_ = new ToggleSwitch;
  predictions_->setObjectName("predictionsEnabled");
  Row(card, Text("Show suggestions while typing", "入力中に予測の候補を出す"), {predictions_},
      Text("Turning this off disables all suggestions, including Tab (presentation mode).",
           "オフにすると、Tab キーの予測も含めて全部止まります（プレゼンテーションモード）。"));
  connect(predictions_, &QCheckBox::toggled, this, [this](bool on) {
    ui_.presentationModeCheckBox->setChecked(!on);
  });
  Row(card, Text("Maximum suggestions", "予測の最大数"), {ui_.suggestionsSizeSpinBox});
  auto* details = Fold(card, "suggestionDetails", Text("Suggestion sources", "予測のもと"));
  for (auto* box : {ui_.historySuggestCheckBox, ui_.dictionarySuggestCheckBox,
                    ui_.realtimeConversionCheckBox}) details->addWidget(box);
  card = Card(page);
  Combo(ui_.historyLearningLevelComboBox, 228);
  Row(card, Text("Conversion history", "変換の学習"), {ui_.historyLearningLevelComboBox},
      Text("Remember the candidates you select and show them higher next time.",
           "選んだ候補を覚えて、次から上に出します。"));
  auto* choose = new QPushButton(Text("Choose...", "選んで消す..."));
  choose->setObjectName("chooseHistory");
  Row(card, Text("Clear saved data", "覚えたものを消す"), {choose},
      Text("Choose conversion learning, input history or unused history to clear.",
           "変換の学習、入力履歴、使っていない履歴から、消すものを選べます。"));
  Row(Card(page), Text("Incognito mode", "シークレットモード"), {ui_.incognitoModeCheckBox},
      ui_.incognitoModeMessage->text());
}

void SettingsLayout::Dictionaries() {
  auto* page = Page("dictionary", Text("Dictionaries", "辞書"));
  ui_.editUserDictionaryButton->setText(Text("Edit...", "編集..."));
  Row(Card(page), Text("User dictionary", "ユーザー辞書"), {ui_.editUserDictionaryButton});
  if (auto* packs = dialog_->findChild<QWidget*>("dictionaryPacksGroup")) {
    auto* card = Card(page);
    auto* title = Label(Text("Additional dictionaries", "追加辞書"), "settingTitle");
    title->setContentsMargins(16,12,16,0);
    card->addWidget(title);
    // The longest English names need a second line in the two-column list.
    for (auto* box : packs->findChildren<QCheckBox*>()) {
      QString name = box->text();
      const int split = name.lastIndexOf(' ', name.size() / 2);
      if (split > 0 && box->fontMetrics().horizontalAdvance(name) > 203) {
        box->setAccessibleName(name);
        name[split] = '\n';
        box->setText(name);
      }
    }
    card->addWidget(packs);
  }
  auto* card = Card(page);
  Row(card, Text("Homonym dictionary", "同音異義語辞書"), {ui_.localUsageDictionaryCheckBox});
  auto* details = Fold(card, "conversionDetails", Text("Special conversions", "特殊変換"));
  auto* grid = new QGridLayout;
  int i = 0;
  for (auto* box : {ui_.singleKanjiConversionCheckBox, ui_.symbolConversionCheckBox,
                    ui_.emoticonConversionCheckBox, ui_.t13nConversionCheckBox,
                    ui_.zipcodeConversionCheckBox, ui_.spellingCorrectionCheckBox,
                    ui_.calculatorCheckBox, ui_.numberConversionCheckBox,
                    ui_.dateConversionCheckBox, ui_.emojiConversionCheckBox}) {
    grid->addWidget(box, i / 2, i % 2);
    ++i;
  }
  details->addLayout(grid);
}

void SettingsLayout::Keys() {
  auto* page = Page("keys", Text("Keys", "キー操作"));
  auto* card = Card(page);
  ui_.editKeymapButton->setText(Text("Edit...", "編集..."));
  ui_.editRomanTableButton->setText(Text("Edit...", "編集..."));
  Combo(ui_.keymapSettingComboBox, 164);
  Row(card, Text("Keymap", "キー設定"), {ui_.keymapSettingComboBox, ui_.editKeymapButton});
  Row(card, Text("Romaji table", "ローマ字テーブル"), {ui_.editRomanTableButton});
  card = Card(page);
  Row(card, Text("Open the candidate window on first conversion", "最初の変換で候補ウィンドウを開く"), {ui_.showCandidateWindowOnInitialConversionCheckBox});
  Combo(ui_.selectionShortcutModeComboBox, 178);
  Row(card, Text("Select candidates with keys", "キーで候補を選ぶ"), {ui_.selectionShortcutModeComboBox});
  Row(card, Text("Use numbers only after moving the selection", "候補を動かしたあとだけ数字で選ぶ"), {ui_.candidateShortcutOnlyAfterMoveCheckBox});
  Row(card, Text("Ignore numeric keypad for selection", "テンキーの数字では選ばない"), {ui_.ignoreNumpadCandidateShortcutCheckBox});
}

void SettingsLayout::Appearance() {
  auto* pages = new QStackedWidget;
  pages->setObjectName("appearancePages");
  auto* home = Page("appearance", Text("Appearance", "見た目"), pages);
  connect(nav_, &QListWidget::currentRowChanged, pages, [pages] {
    pages->setCurrentIndex(0);
  });
  auto* placement = Card(home);
  auto* position = qobject_cast<QComboBox*>(Control("candidateWindowPositionComboBox"));
  auto* gap = qobject_cast<QComboBox*>(Control("candidateWindowGapComboBox"));
  Combo(position, 200);
  Combo(gap, 200);
  Row(placement, Text("Candidate and suggestion position", "候補と予測の窓の位置"),
      {position}, {}, qobject_cast<QLabel*>(Control("candidateWindowPositionHint")));
  Row(placement, Text("Gap from text", "文字とのすき間"), {gap});

  auto* windows = Card(home);
  auto* tabs = ui_.inputAppearanceTab->findChild<QTabWidget*>("rendererWindowAppearanceTabs");
  // Keep the original editor instances and all their connections. The inner
  // tab pages already contain a fixed preview and one scrollable editor.
  auto editor = [&](const QString& id, const QString& title, const QString& hint,
                    QWidget* content, QWidget* preview = nullptr,
                    QVBoxLayout* section = nullptr) {
    auto* change = new QPushButton(Text("Change...", "変更..."));
    change->setObjectName(id + "Change");
    change->setAccessibleName(title + " " + change->text());
    change->setAutoDefault(false);
    Row(section ? section : windows, title, {change}, hint, nullptr, section != nullptr);

    auto* page = new QWidget;
    page->setObjectName("appearanceEditor");
    page->setAccessibleName(title);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 13, 12, 6);
    layout->setSpacing(6);
    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(8, 0, 8, 0);
    bar->setSpacing(12);
    auto* back = new QPushButton(Text("‹ Appearance", "‹ 見た目"));
    back->setObjectName(id + "Back");
    back->setAutoDefault(false);
    back->setProperty("appearanceBack", true);
    bar->addWidget(back);
    bar->addWidget(Label(title, "settingsHeading"), 1);
    layout->addLayout(bar);

    QScrollArea* scroll;
    if (const int index = tabs->indexOf(content); index >= 0) {
      tabs->removeTab(index);
      layout->addWidget(content, 1);
      content->show();
      scroll = content->findChild<QScrollArea*>();
    } else {
      if (preview) layout->addWidget(preview);
      scroll = new QScrollArea;
      scroll->setWidgetResizable(true);
      scroll->setFrameShape(QFrame::NoFrame);
      scroll->setWidget(content);
      layout->addWidget(scroll, 1);
    }
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->widget()->setProperty("editorBody", true);
    StyleEditorButtons(content);
    for (auto* combo : content->findChildren<QComboBox*>()) {
      new DownArrow(combo);
      if (combo->objectName().contains("Font")) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(8);
      }
    }
    pages->addWidget(page);
    connect(change, &QPushButton::clicked, pages, [=] {
      pages->setCurrentWidget(page);
      scroll->verticalScrollBar()->setValue(0);
      back->setFocus();
    });
    connect(back, &QPushButton::clicked, pages, [=] {
      pages->setCurrentIndex(0);
      change->setFocus();
    });
  };
  editor("candidate", Text("Candidate window", "候補ウィンドウ"),
         Text("Colors, size, font and shadow", "配色、大きさ、フォント、影"),
         Control("candidateWindowAppearanceTab"));
  editor("suggest", Text("Suggestion window", "サジェストウィンドウ"),
         Text("Predictions while typing. Can match the candidate window.",
              "入力中の予測の窓。候補ウィンドウと同じ見た目にもできます。"),
         Control("suggestWindowAppearanceTab"));
#if defined(__APPLE__) || defined(_WIN32)
  // Only the navigation row depends on the saved ruby visibility setting.
  // In particular, never discard or reset the editor while it is hidden.
  auto* ruby = new QWidget;
  auto* row = new QVBoxLayout(ruby);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(0);
  windows->addWidget(ruby);
  editor("ruby", Text("Ruby window", "ルビウィンドウ"), {},
         Control("rubyWindowAppearanceTab"), nullptr, row);
  ruby->setVisible(ui_.showLiveConversionRubyWindow->isChecked());
  connect(ui_.showLiveConversionRubyWindow, &QCheckBox::toggled,
          ruby, &QWidget::setVisible);
#endif
  auto* status = Control("conversionStatusAppearanceGroupBox");
  Control("conversionStatusHeaderLabel")->parentWidget()->hide();
  status->layout()->setContentsMargins(0, 6, 0, 8);
  editor("status", Text("Conversion status indicator", "変換状態インジケータ"),
         Text("Badges for AI candidates and corrections", "AI候補あり、補正ありなどのバッジ"),
         status, Control("conversionStatusLivePreview")->parentWidget());
#ifdef _WIN32
  editor("preedit", Text("Composition colors", "未確定文字の配色"), {},
         ui_.preeditDisplayColorGroupBox);
  editor("mode", Text("Input mode indicator", "入力モードの表示"), {},
         Control("modeIndicatorAppearanceGroupBox"),
         Control("modeIndicatorLivePreview")->parentWidget());
#endif
  auto* reset = Control("rendererAppearanceResetButton");
  reset->setFixedWidth(108);
  Row(Card(home),
      Text("Reset the appearance of candidate, suggestion and related windows",
           "候補・サジェストなどの窓の見た目を初期設定に戻す"), {reset});
}

void SettingsLayout::Other() {
#if defined(__APPLE__) || defined(_WIN32) || !defined(NDEBUG)
  auto* page = Page("other", Text("Other", "その他"));
#ifdef __APPLE__
  auto* card = Card(page);
  Row(card, Text("Launch at login", "ログイン時の起動"), {ui_.startupCheckBox});
  Row(card, Text("Debug mode", "デバッグモード"), {Control("mozlumiDebugLogCheckBox")},
      Text("Record diagnostic information on this Mac. Typed text is not recorded.",
           "不具合を調べるための記録をこの Mac に残します。入力した文字そのものは記録しません。"));
#elif defined(_WIN32)
  Card(page)->addWidget(ui_.miscDefaultIMEWidget);
  Combo(qobject_cast<QComboBox*>(Control("windowsImeIconStyleComboBox")), 216);
  Card(page)->addWidget(Control("windowsImeIconStyleGroup"));
  Card(page)->addWidget(ui_.miscAdministrationWidget);
#endif
#ifndef NDEBUG
  Combo(ui_.verboseLevelComboBox, 135);
  Row(Card(page), Text("Log level", "ログレベル"), {ui_.verboseLevelComboBox});
#endif
#endif
}

void SettingsLayout::About() {
  auto* page = Page("about", Text("About Mozlumi", "もずるみについて"));
  auto* banner = new QWidget;
  banner->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  auto* header = new QHBoxLayout(banner);
  header->setContentsMargins(0, 0, 0, 0);
  auto* icon = new QLabel;
  icon->setObjectName("aboutIcon");
  icon->setPixmap(QPixmap(":/product_logo.png").scaled(144, 144, Qt::KeepAspectRatio, Qt::SmoothTransformation));
  icon->setFixedSize(72, 72);
  icon->setScaledContents(true);
  header->setSpacing(14);
  header->addWidget(icon);
  auto* text = new QVBoxLayout;
  text->addStretch();
  text->addWidget(Label(GuiUtil::ProductName(), "settingsHeading"));
  text->addWidget(Label(about::VersionText(), "aboutVersion"));
  text->addStretch();
  header->addLayout(text, 1);
  page->addWidget(banner);
  Row(Card(page), Text("Check for updates once a day", "アップデートを 1 日 1 回確認する"),
      {ui_.updateCheckCheckBox},
      Text("Contacts GitHub.",
           "GitHub に問い合わせます。"));
  auto link = [this](QVBoxLayout* card, const QString& label, const char* target,
                     const QString& action, const QString& hint = {}) {
    auto* button = new QPushButton(action);
    const QString url = about::ReplaceString(QString::fromLatin1(target));
    button->setProperty("destination", url);
    button->setAccessibleName(label + " " + action);
    connect(button, &QPushButton::clicked, this, [url] { about::OpenLink(url); });
    Row(card, label, {button}, hint);
  };
  auto* links = Card(page);
  link(links, Text("Product information", "製品情報"), "[ProductUrl]", Text("Open", "開く"),
      Text("Open the Mozlumi page on Curren Lab in your browser.",
           "カレンラボのもずるみのページを、ブラウザで開きます。"));
  link(links, "GitHub", "[ForumUrl]", Text("Open", "開く"));
  auto* credits = Card(page);
  QString model = about::ModelText();
  if (!model.isEmpty()) {
    const bool japanese = model.startsWith(QStringLiteral("AI モデル："));
    const QString title_text = japanese ? QStringLiteral("AI モデル") : QStringLiteral("AI model");
    auto* title = Label(title_text, "aboutModelTitle");
    title->setContentsMargins(16, 11, 16, 2);
    credits->addWidget(title);
    model.remove(0, title_text.size() + (japanese ? 1 : 2));
    model.replace("CC BY-SA 4.0", QStringLiteral("CC\u00a0BY\u2011SA\u00a04.0"));
    auto* line = Label(model, "aboutModel");
    line->setContentsMargins(16, 0, 16, 12);
    credits->addWidget(line);
  }
  link(credits, Text("Open source software", "利用しているオープンソースソフトウェア"),
       "file://credits_en.html", Text("View list", "一覧を見る"));
  page->addWidget(Label(QStringLiteral("Copyright 2026 Curren Lumi Project.\n"
                                      "Portions Copyright 2026 koyasi777, 2010-2026 Google LLC."),
                        "settingNote"));
}

void SettingsLayout::DescribePlacement() {
  const int mode = placement_->currentIndex();
  position_hint_->setText(mode == 0
        ? Text("Keep the regular conversion first.", "通常の変換を 1 番目に残します。")
        : mode == 4
        ? Text("Prefer the AI candidate whenever available.", "AI の候補があれば 1 番目にします。")
        : Text("Use the first position when the context matches.",
               "前の文の流れにはっきり合うときだけ、1 番目にします。"));
  position_hint_->show();
}

void SettingsLayout::Refresh() {
  // Reflect the underlying properties without writing the visible summary
  // back to them (e.g. both punctuation modes, or partially enabled feedback).
  const QSignalBlocker a(punctuation_), b(placement_), c(learning_), d(predictions_);
  const int mode = ui_.useAutoConversion->isChecked() ? 1 : ui_.useDirectCommit->isChecked() ? 2 : 0;
  punctuation_->setCurrentIndex(mode);
  convert_marks_->setVisible(mode == 1);
  commit_marks_->setVisible(mode == 2);
  const bool ai = ui_.aiConversionCheckBox->isEnabled() && ui_.aiConversionCheckBox->isChecked();
  placement_->setEnabled(ai);
  const int strength = qobject_cast<QComboBox*>(Control("aiAutoFirstStrengthComboBox"))->currentData().toInt();
  placement_->setCurrentIndex(qobject_cast<QCheckBox*>(Control("aiCandidateFirstCheckBox"))->isChecked() ? 4 :
      !qobject_cast<QCheckBox*>(Control("aiCandidateAutoFirstCheckBox"))->isChecked() ? 0 :
      strength == Config::AI_AUTO_FIRST_WEAK ? 1 : strength == Config::AI_AUTO_FIRST_STRONG ? 3 : 2);
  DescribePlacement();
  learning_->setEnabled(ai);
  learning_->setChecked(ui_.zenzFeedbackRecordingCheckBox->isChecked() ||
                        ui_.zenzFeedbackReuseCheckBox->isChecked() ||
                        ui_.zenzMozcHistoryLearningCheckBox->isChecked());
  predictions_->setEnabled(ui_.presentationModeCheckBox->isEnabled());
  predictions_->setChecked(!ui_.presentationModeCheckBox->isChecked());
}

bool SettingsLayout::eventFilter(QObject* source, QEvent* event) {
  if (event->type() == QEvent::ApplicationPaletteChange &&
      (QApplication::palette().color(QPalette::Window).lightness() < 128) != dark_) {
    ApplyTheme();
  }
  return QObject::eventFilter(source, event);
}

void SettingsLayout::ApplyTheme() {
  dark_ = QApplication::palette().color(QPalette::Window).lightness() < 128;
  const auto c = [this](const char* light, const char* dark) {
    return QString::fromLatin1(dark_ ? dark : light);
  };
  for (int i = 0; i < nav_->count(); ++i) {
    auto* item = nav_->item(i);
    const QString id = item->data(Qt::UserRole).toString();
    QIcon icon(CategoryIcon(id, QColor(c("#6b655e", "#b5aea6"))));
    const auto active = CategoryIcon(id, QColor(c("#9a4e00", "#ffc874")));
    icon.addPixmap(active, QIcon::Selected);
    icon.addPixmap(active, QIcon::Selected, QIcon::On);
    item->setIcon(icon);
  }
  const QColor muted = DisabledTextColor();
  dialog_->setStyleSheet(QStringLiteral(R"(
    QDialog#ConfigDialog, #settingsPages, #settingsContent {background:%1;}
    #settingsCategories {background:%2; border:0; border-right:1px solid %3;
        padding:14px 9px; font-size:14px; color:%4; outline:0;}
    #settingsCategories::item {padding-left:8px; border-radius:8px; margin-bottom:2px;}
    #settingsCategories::item:selected {background:%6; color:%4; font-weight:bold;}
    #settingsFooter {background:%2; border-top:1px solid %3;}
    #settingsCard {background:%7; border:1px solid %8; border-radius:10px;}
    #settingsRule {background:%3; border:none;}
    #settingsContent QLabel, #settingsContent QCheckBox {font-size:14px; color:%4;}
    #appearanceEditor, #appearanceEditor QScrollArea {background:%1;}
    #appearanceEditor QWidget {font-size:13px;}
    #appearanceEditor #settingsHeading {font-size:18px; color:%4; font-weight:bold;}
    #appearanceEditor QGroupBox {background:%7; color:%4; border:1px solid %8;
        border-radius:9px; margin-top:10px; padding-top:8px;}
    #appearanceEditor QGroupBox::title {subcontrol-origin:margin; left:10px; padding:0 4px;}
    #appearanceEditor QScrollArea QWidget[editorBody="true"] {background:%1;}
    #appearanceEditor QComboBox {background:%9; color:%4; border:1px solid %10;
        border-radius:7px; padding:3px 8px; min-height:22px;}
    #appearanceEditor QComboBox::drop-down {width:20px; border:none;}
    #appearanceEditor QComboBox::down-arrow {image:none; width:0; height:0;}
    #appearanceEditor QPushButton[appearanceBack="true"] {
        color:%4; border:1px solid %10; border-radius:7px; padding:6px 11px; background:%9;}
    #appearanceEditor QPushButton[appearanceBack="true"]:hover {background:%6;}
    #appearanceEditor QPushButton[appearanceBack="true"]:focus,
    #appearanceEditor QComboBox:focus {border-color:%12;}
    #appearanceEditor QComboBox:disabled {color:%5;}
    #settingsContent QComboBox::drop-down {width:20px; border:1px solid transparent; border-radius:7px;}
    #settingsContent QComboBox::down-arrow {width:9px; height:7px;}
    #settingsFooter QDialogButtonBox {button-layout:3;}
    #settingsContent #settingsHeading {font-size:20px; font-weight:bold;}
    #settingsContent #detailHeading {font-size:13px; font-weight:bold;}
    #settingsContent #candidateWindowPositionHint,
    #settingsContent #settingNote, #settingsContent #aboutModel {font-size:12px; color:%5;}
    #settingsContent QToolButton {text-align:left; padding-left:12px; background:transparent;
        border:1px solid transparent; color:%4; font-size:14px;}
    #appearanceEditor QPushButton[settingsAction="true"], #settingsSubdialog QPushButton,
    #settingsContent QPushButton, #settingsFooter QPushButton,
    #settingsContent QComboBox, #settingsContent QLineEdit {
        background:%9; border:1px solid %10; border-radius:7px; color:%4; font-size:13px;
        padding:3px 8px; min-height:22px;}
    #settingsSubdialog QPushButton, #settingsContent QPushButton,
    #settingsFooter QPushButton {min-width:64px; padding:4px 12px;}
    #appearanceEditor QPushButton[settingsAction="true"] {padding:4px 8px;}
    #appearanceEditor QPushButton[shadowDirection="true"] {
        color:%4; border:1px solid %10; border-radius:6px; padding:0; background:%9;}
    #appearanceEditor QPushButton[shadowDirection="true"]:hover,
    #appearanceEditor QPushButton[settingsAction="true"]:hover,
    #settingsSubdialog QPushButton:hover {background:%6;}
    #appearanceEditor QPushButton[currentDirection="true"] {
        background:%11; border-color:%11; color:white; font-weight:bold;}
    #settingsSubdialog #settingsOk:enabled,
    #settingsFooter #settingsOk {background:%11; color:white; font-weight:bold; border-color:%11;}
    #settingsPages QSpinBox {
        background:%9; color:%4; border:1px solid %10; border-radius:7px;
        font-size:13px; padding:3px 34px 3px 8px;}
    #settingsPages QSpinBox:focus {border-color:%12;}
    #settingsPages QSpinBox::up-button, #settingsPages QSpinBox::down-button {
        subcontrol-origin:border; subcontrol-position:top right;
        width:%16px; height:30px; background:transparent;
        border:0; border-left:1px solid %10;}
    #settingsPages QSpinBox::down-button {right:%16px;}
    #settingsPages QSpinBox::up-button {border-top-right-radius:6px; border-bottom-right-radius:6px;}
    #settingsPages QSpinBox::up-button:hover, #settingsPages QSpinBox::down-button:hover {background:%6;}
    #settingsPages QSpinBox::up-arrow, #settingsPages QSpinBox::down-arrow {image:none; width:0; height:0;}
    #settingsPages QCheckBox, #settingsSubdialog QCheckBox {spacing:9px;}
    #settingsPages QCheckBox::indicator, #settingsSubdialog QCheckBox::indicator {
        width:16px; height:16px; border:1px solid %13; border-radius:4px; background:%9;}
    #settingsPages QCheckBox::indicator:checked, #settingsSubdialog QCheckBox::indicator:checked {
        background:%14; border-color:%14; image:url(:/settings_check.png);}
    #settingsPages QCheckBox::indicator:focus, #settingsSubdialog QCheckBox::indicator:focus {
        border:2px solid %12; width:14px; height:14px;}
    #settingsPages QScrollBar:vertical,
    #settingsSubdialog QScrollBar:vertical {background:transparent; width:12px; margin:0; border:0;}
    #settingsPages QScrollBar::handle:vertical,
    #settingsSubdialog QScrollBar::handle:vertical {background:%10; border-radius:3px; min-height:36px; margin:3px;}
    #settingsPages QScrollBar::handle:vertical:hover,
    #settingsSubdialog QScrollBar::handle:vertical:hover {background:%15;}
    #settingsPages QScrollBar::add-line:vertical,
    #settingsPages QScrollBar::sub-line:vertical,
    #settingsSubdialog QScrollBar::add-line:vertical,
    #settingsSubdialog QScrollBar::sub-line:vertical {height:0; border:0;}
    #settingsPages QScrollBar::add-page:vertical,
    #settingsPages QScrollBar::sub-page:vertical,
    #settingsSubdialog QScrollBar::add-page:vertical,
    #settingsSubdialog QScrollBar::sub-page:vertical {background:transparent;}
    #settingsContent QPushButton:hover, #settingsFooter QPushButton:hover,
    #settingsContent QToolButton:hover {background:%6; color:%4;}
    #appearanceEditor QLabel:disabled, #appearanceEditor QGroupBox:disabled,
    #appearanceEditor QCheckBox:disabled, #appearanceEditor QSpinBox:disabled,
    #appearanceEditor QSpinBox QLineEdit:disabled,
    #appearanceEditor QPushButton[settingsAction="true"]:disabled,
    #appearanceEditor QPushButton[shadowDirection="true"]:disabled,
    #settingsSubdialog QLabel:disabled, #settingsSubdialog QCheckBox:disabled,
    #settingsSubdialog QPushButton:disabled,
    #settingsContent QWidget:disabled, #settingsFooter QPushButton:disabled {color:%5;}
    #appearanceEditor QPushButton[settingsAction="true"]:focus,
    #appearanceEditor QPushButton[shadowDirection="true"]:focus,
    #settingsSubdialog QPushButton:focus,
    #settingsContent QPushButton:focus, #settingsContent QComboBox:focus,
    #settingsContent QLineEdit:focus, #settingsContent QToolButton:focus,
    #settingsFooter QPushButton:focus {border:1px solid %11;}
  )").arg(c("#f7f5f3","#1f1d1b"),c("#efece8","#272422"),c("#dcd7d0","#3a3633"),
          c("#24211e","#f2eee9"),muted.name(),c("#fbdcab","#5c3b0c"),
          c("#ffffff","#2b2826"),c("#e2dfda","#3d3936"),c("#ffffff","#3a3633"))
     .arg(c("#c9c4bd","#565049"), c("#a85500","#c26500"), c("#a85500","#e08a1a"),
          c("#8a837b","#9b938a"), c("#d07000","#c26500"), c("#a9a29a","#756e66"))
     .arg(kStepWidth));
  StyleCharacterForms(ui_.characterFormEditor, muted);
  // Keep the standard roles and clicked() signal, only change their order.
  auto* box = ui_.configDialogButtonBox;
  if (auto* buttons = qobject_cast<QBoxLayout*>(box->layout())) {
    buttons->addWidget(box->button(QDialogButtonBox::Cancel));
    buttons->addWidget(box->button(QDialogButtonBox::Apply));
    buttons->addWidget(box->button(QDialogButtonBox::Ok));
  }
}

}  // namespace mozc::gui
