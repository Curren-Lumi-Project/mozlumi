// Copyright 2026
// Licensed under the same terms as Mozc.

#include <initializer_list>
#include <cstdint>
#include <memory>
#include "google/protobuf/util/message_differencer.h"

#include <QtCore/QTranslator>
#include <QtCore/QUrl>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QSpinBox>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QLineEdit>
#include <QtCore/QDir>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QFileSystemWatcher>
#include <QtCore/QTimer>
#include <QtGui/QMouseEvent>
#include <QtGui/QPalette>
#include <QtGui/QKeyEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QColorDialog>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QListWidget>

#include "gui/base/singleton_window_helper.h"
#include "gui/about_dialog/about_details.h"
#include "gui/config_dialog/settings_window.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "client/client_mock.h"
#include "config/config_handler.h"
#include "zenz/zenz_cpu.h"
#include "gui/config_dialog/config_dialog.h"
#include "gui/config_dialog/toggle_switch.h"
#include "protocol/config.pb.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

#ifdef __APPLE__
static void LoadTranslations() {
  Q_INIT_RESOURCE(qrc_config_dialog);
  Q_INIT_RESOURCE(qrc_about_dialog);
}
#endif

namespace mozc::gui {
namespace {

using Config = config::Config;
using Style = Config::ConversionStatusIndicatorStyle;
using config::ConfigHandler;

struct SampleColor {
  const char* button;
  uint32_t (Style::*read)() const;
  uint32_t default_color;
  uint32_t test_color;
};

constexpr SampleColor kColors[] = {
    {"conversionStatusAiCandidateColorButton", &Style::ai_candidate_color,
     0xf39800, 0x12ab34},
    {"conversionStatusTypoCandidateColorButton", &Style::typo_candidate_color,
     0x8e5cc4, 0x4567ab},
    {"conversionStatusMisreadingCandidateColorButton",
     &Style::misreading_candidate_color, 0x3a7bd5, 0x912456},
};

// The UI uses the real config file operations in the temporary profile.
// Only the connection to the running IME is replaced.
class LocalConfigClientFactory : public client::ClientFactoryInterface {
 public:
  LocalConfigClientFactory() { client::ClientFactory::SetClientFactory(this); }
  ~LocalConfigClientFactory() override {
    client::ClientFactory::SetClientFactory(nullptr);
  }

  Config* memory = nullptr;
  client::ClientMock* current = nullptr;
  std::unique_ptr<client::ClientInterface> NewClient() override {
    auto client = std::make_unique<::testing::NiceMock<client::ClientMock>>();
    ON_CALL(*client, CheckVersionOrRestartServer())
        .WillByDefault(::testing::Return(true));
    ON_CALL(*client, GetConfig(::testing::_))
        .WillByDefault([](Config* config) {
          ConfigHandler::Reload();
          *config = *ConfigHandler::GetSharedConfig();
          return true;
        });
    ON_CALL(*client, SetConfig(::testing::_))
        .WillByDefault([](const Config& config) {
          ConfigHandler::SetConfig(config);
          return true;
        });
    current = client.get();
    if (memory != nullptr) {
      ON_CALL(*client, GetConfig(::testing::_))
          .WillByDefault([this](Config* config) { *config = *memory; return true; });
      ON_CALL(*client, SetConfig(::testing::_))
          .WillByDefault([this](const Config& config) { *memory = config; return true; });
    }
    return client;
  }
};

// Vary the entire configuration, including the nested appearance settings.
void AlternateValues(google::protobuf::Message* message) {
  using Field = google::protobuf::FieldDescriptor;
  const auto* descriptor = message->GetDescriptor();
  const auto* r = message->GetReflection();
  for (int i = 0; i < descriptor->field_count(); ++i) {
    const auto* f = descriptor->field(i);
    if (f->is_repeated()) continue;
    switch (f->cpp_type()) {
      case Field::CPPTYPE_MESSAGE:
        AlternateValues(r->MutableMessage(message, f));
        break;
      case Field::CPPTYPE_BOOL:
        r->SetBool(message, f, !r->GetBool(*message, f));
        break;
      case Field::CPPTYPE_ENUM: {
        const auto* type = f->enum_type();
        const auto* old = r->GetEnum(*message, f);
        r->SetEnum(message, f, type->value((old->index() + 1) % type->value_count()));
        break;
      }
      case Field::CPPTYPE_UINT32: {
        const auto value = r->GetUInt32(*message, f);
        r->SetUInt32(message, f, value >= 100 ? value - 1 : value + 1);
        break;
      }
      case Field::CPPTYPE_INT32:
        r->SetInt32(message, f, r->GetInt32(*message, f) + 1);
        break;
      case Field::CPPTYPE_UINT64:
        r->SetUInt64(message, f, 0xffe);
        break;
      case Field::CPPTYPE_STRING:
        r->SetString(message, f, "Test");
        break;
      default:
        break;
    }
  }
}

void CheckToggle() {
  ToggleSwitch box;
  box.show();
  box.setFocus();
  QApplication::processEvents();
  for (bool enabled : {true, false, true}) {
    box.setEnabled(enabled);
    const bool before = box.isChecked();
    for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
      QKeyEvent space(type, Qt::Key_Space, Qt::NoModifier);
      QApplication::sendEvent(&box, &space);
    }
    EXPECT_EQ(box.isChecked(), enabled ? !before : before);
  }
}

void CheckUnedited(LocalConfigClientFactory& factory) {
  Config sample = ConfigHandler::GetProductDefaultConfig();
  AlternateValues(&sample);
  sample.set_session_keymap(Config::ATOK);
  sample.set_use_auto_conversion(true);
  sample.set_use_direct_commit(true);
  sample.set_auto_conversion_key(3);
  sample.set_direct_commit_key(11);
  for (auto& rule : *sample.mutable_character_form_rules()) {
    rule.set_conversion_character_form(Config::HALF_WIDTH);
  }
  Config before = sample;
  // Build 144 already normalizes the Windows keyboard flag, the legacy
  // dark flag and font weights between the editor's available steps.
#if defined(__APPLE__) || defined(__linux__)
  before.set_use_keyboard_to_change_preedit_method(false);
  before.set_use_dark_mode_candidate_window(false);
  before.set_candidate_window_font_weight(400);
  before.set_suggest_window_font_weight(400);
#endif
#ifdef __APPLE__  // Linux does not edit ruby.
  before.set_ruby_window_font_weight(400);
#endif
  factory.memory = &sample;
  {
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    dialog.findChild<QDialogButtonBox*>("configDialogButtonBox")
        ->button(QDialogButtonBox::Ok)->click();
  }
  factory.memory = nullptr;
  google::protobuf::util::MessageDifferencer diff;
  std::string changes;
  diff.ReportDifferencesToString(&changes);
  EXPECT_TRUE(diff.Compare(before, sample)) << changes;
}

bool CanExerciseAiSettings() {
#ifdef __linux__
  return zenz::HasZenzCpu();
#else
  // The Linux/Windows x64 CPU check does not apply to the Mac dialog.
  return true;
#endif
}

void CheckGroups(LocalConfigClientFactory& factory) {
  const bool use_ai = CanExerciseAiSettings();
  constexpr Config::AiAutoFirstStrength strength[] = {
      Config::AI_AUTO_FIRST_WEAK, Config::AI_AUTO_FIRST_NORMAL,
      Config::AI_AUTO_FIRST_STRONG};
  // Enumerate each group's input states and every possible new selection.
  for (int i = 0; i < 60; ++i) {
    SCOPED_TRACE(i);
    Config c = ConfigHandler::GetProductDefaultConfig();
    c.set_use_auto_conversion(i % 2);
    c.set_use_direct_commit((i / 2) % 2);
    c.set_auto_conversion_key(3);
    c.set_direct_commit_key(257);
    c.set_use_ai_conversion(true);
    c.set_ai_candidate_first(i % 2);
    c.set_ai_candidate_auto_first((i / 2) % 2);
    c.set_ai_auto_first_strength(strength[(i / 4) % 3]);
    c.set_use_zenz_feedback_recording(i & 1);
    c.set_use_zenz_feedback_reuse(i & 2);
    c.set_use_zenz_mozc_history_learning(i & 4);
    c.set_presentation_mode(i & 1);
    const auto old = c;
    factory.memory = &c;
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    auto* a = dialog.findChild<QComboBox*>("punctuationAction");
    auto* b = dialog.findChild<QComboBox*>("aiPlacement");
    auto* learn = dialog.findChild<QCheckBox*>("aiLearning");
    auto* predict = dialog.findChild<QCheckBox*>("predictionsEnabled");
    ASSERT_TRUE(a && b && learn && predict);
    const int original_a = c.use_auto_conversion() ? 1 : c.use_direct_commit() ? 2 : 0;
    EXPECT_EQ(a->currentIndex(), original_a);
    EXPECT_EQ(b->currentIndex(), c.ai_candidate_first() ? 4 :
        c.ai_candidate_auto_first() ? 1 + (i / 4) % 3 : 0);
    EXPECT_EQ(learn->isChecked(), !!(i & 7));
    EXPECT_EQ(predict->isChecked(), !c.presentation_mode());
    const int next_a = (i / 4) % 3;
    const int next_b = use_ai ? i / 12 : b->currentIndex();
    a->setCurrentIndex(next_a);
    if (use_ai) b->setCurrentIndex(next_b);
    const bool change = (i & 8) != 0;
    if (change) {
      predict->click();
      if (use_ai) learn->click();
    }
    dialog.findChild<QDialogButtonBox*>("configDialogButtonBox")
        ->button(QDialogButtonBox::Ok)->click();
    factory.memory = nullptr;
    EXPECT_EQ(c.use_auto_conversion(), next_a == 1);
    EXPECT_EQ(c.use_direct_commit(), original_a == next_a ? old.use_direct_commit() : next_a == 2);
    EXPECT_EQ(c.auto_conversion_key(), 3);
    EXPECT_EQ(c.direct_commit_key(), 257);
    EXPECT_EQ(c.presentation_mode(), old.presentation_mode() != change);
    if (!use_ai) {
      EXPECT_EQ(c.ai_candidate_first(), old.ai_candidate_first());
      EXPECT_EQ(c.ai_candidate_auto_first(), old.ai_candidate_auto_first());
      EXPECT_EQ(c.ai_auto_first_strength(), old.ai_auto_first_strength());
      EXPECT_EQ(c.use_zenz_feedback_recording(), old.use_zenz_feedback_recording());
      EXPECT_EQ(c.use_zenz_feedback_reuse(), old.use_zenz_feedback_reuse());
      EXPECT_EQ(c.use_zenz_mozc_history_learning(), old.use_zenz_mozc_history_learning());
      continue;
    }
    EXPECT_EQ(c.ai_candidate_first(), next_b == 4);
    EXPECT_EQ(c.ai_candidate_auto_first(), next_b == 4 ? old.ai_candidate_auto_first() : next_b > 0);
    EXPECT_EQ(c.ai_auto_first_strength(), next_b == 0 || next_b == 4 ?
              old.ai_auto_first_strength() : strength[next_b - 1]);
    EXPECT_EQ(c.use_zenz_feedback_recording(), change ? !(i & 7) : bool(i & 1));
    EXPECT_EQ(c.use_zenz_feedback_reuse(), change ? !(i & 7) : bool(i & 2));
    EXPECT_EQ(c.use_zenz_mozc_history_learning(), change ? !(i & 7) : bool(i & 4));
  }
}

void CheckResetAndErase(LocalConfigClientFactory& factory) {
  Config defaults = ConfigHandler::GetProductDefaultConfig();
  Config c = defaults;
  c.set_use_auto_conversion(true);
  c.set_ai_candidate_first(true);
  c.set_use_ai_conversion(true);
  c.set_presentation_mode(true);
  factory.memory = &c;
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  auto* learning = dialog.findChild<QCheckBox*>("aiLearning");
  auto* reuse = dialog.findChild<QCheckBox*>("zenzFeedbackReuseCheckBox");
  ASSERT_TRUE(learning && reuse);
  if (CanExerciseAiSettings()) {
    learning->setChecked(false);
    reuse->click();
    EXPECT_TRUE(learning->isChecked());
    reuse->click();
    EXPECT_FALSE(learning->isChecked());
  }
  QTimer::singleShot(0, [] {
    auto* confirm = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    ASSERT_NE(confirm, nullptr);
    confirm->button(QMessageBox::Ok)->click();
  });
  dialog.findChild<QPushButton*>("resetToDefaultsButton")->click();
  EXPECT_EQ(dialog.findChild<QComboBox*>("punctuationAction")->currentIndex(),
            defaults.use_auto_conversion() ? 1 : defaults.use_direct_commit() ? 2 : 0);
  EXPECT_EQ(dialog.findChild<QComboBox*>("aiPlacement")->currentIndex(),
            defaults.ai_candidate_first() ? 4 : defaults.ai_candidate_auto_first() ?
            (defaults.ai_auto_first_strength() == Config::AI_AUTO_FIRST_STRONG ? 3 :
             defaults.ai_auto_first_strength() == Config::AI_AUTO_FIRST_NORMAL ? 2 : 1) : 0);
  EXPECT_EQ(learning->isChecked(), defaults.use_zenz_feedback_recording() ||
            defaults.use_zenz_feedback_reuse() || defaults.use_zenz_mozc_history_learning());
  EXPECT_EQ(dialog.findChild<QCheckBox*>("predictionsEnabled")->isChecked(), !defaults.presentation_mode());
  auto* erase = dialog.findChild<QPushButton*>("chooseHistory");
  ASSERT_NE(erase, nullptr);
  for (int mode : {0, 1, 2}) {
    ON_CALL(*factory.current, ClearUserHistory()).WillByDefault(::testing::Return(true));
    EXPECT_CALL(*factory.current, ClearUserHistory()).Times(mode == 1);
    ON_CALL(*factory.current, ClearUserPrediction()).WillByDefault(::testing::Return(true));
    EXPECT_CALL(*factory.current, ClearUserPrediction()).Times(mode == 1);
    ON_CALL(*factory.current, ClearUnusedUserPrediction()).WillByDefault(::testing::Return(false));
    EXPECT_CALL(*factory.current, ClearUnusedUserPrediction()).Times(mode == 2);
    bool failed = false;
    QTimer::singleShot(0, [&] {
      auto* prompt = qobject_cast<QDialog*>(QApplication::activeModalWidget());
      ASSERT_NE(prompt, nullptr);
      auto* ok = prompt->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
      auto* unused = prompt->findChild<QCheckBox*>("eraseUnused");
      EXPECT_FALSE(ok->isEnabled());
      unused->click();
      EXPECT_TRUE(ok->isEnabled());
      if (mode == 0) {
        prompt->reject();
        return;
      }
      if (mode == 1) {
        auto* all = prompt->findChild<QCheckBox*>("eraseAll");
        all->click();
        EXPECT_FALSE(unused->isChecked());
        EXPECT_FALSE(unused->isEnabled());
        all->click();
        EXPECT_TRUE(unused->isEnabled());
        EXPECT_FALSE(unused->isChecked());
        EXPECT_FALSE(ok->isEnabled());
        prompt->findChild<QCheckBox*>("eraseLearning")->click();
        all->click();
      } else {
        QTimer::singleShot(0, [&] {
          auto* error = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
          ASSERT_NE(error, nullptr);
          failed = error->text().contains("unused", Qt::CaseInsensitive) ||
                   error->text().contains("使っていない");
          error->accept();
        });
      }
      ok->click();
    });
    erase->click();
    EXPECT_EQ(failed, mode == 2);
    ::testing::Mock::VerifyAndClearExpectations(factory.current);
  }
  factory.memory = nullptr;
}

void CheckStepButtons() {
  ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig());
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  dialog.findChild<QListWidget*>("settingsCategories")->setCurrentRow(3);
  dialog.show();
  QApplication::processEvents();
  auto* spin = dialog.findChild<QSpinBox*>("suggestionsSizeSpinBox");
  ASSERT_TRUE(spin && spin->isVisible() && spin->isEnabled());
  auto click = [spin](int offset) {
    const QPoint point(spin->width() - offset, spin->height() / 2);
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
      QMouseEvent event(type, point, spin->mapToGlobal(point), Qt::LeftButton,
                        type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                        Qt::NoModifier);
      QApplication::sendEvent(spin, &event);
    }
  };
  auto press = [spin](Qt::Key key) {
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(spin, &event);
  };
  spin->setValue(3);
  click(15);
  EXPECT_EQ(spin->value(), 4);
  click(45);
  EXPECT_EQ(spin->value(), 3);
  press(Qt::Key_Up);
  EXPECT_EQ(spin->value(), 4);
  press(Qt::Key_Down);
  EXPECT_EQ(spin->value(), 3);
  spin->setValue(spin->maximum());
  click(15);
  EXPECT_EQ(spin->value(), spin->maximum());
  spin->setValue(spin->minimum());
  click(45);
  EXPECT_EQ(spin->value(), spin->minimum());
}

void CheckLockNotifications() {
  SingletonWindowHelper helper("settings_watch_test");
  auto dialog = CreateSettingsWindow(helper, SettingsStart::kTyping,
                                     ConfigDialog::LoginItems::kIsolated);
  ASSERT_NE(dialog, nullptr);
  const auto path = QString::fromStdString(helper.lock_filename());
  auto* watcher = dialog->findChild<QFileSystemWatcher*>();
  ASSERT_NE(watcher, nullptr);
  ASSERT_TRUE(watcher->files().contains(path));
  auto wait_for = [](auto ready) {
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
      if (ready()) loop.quit();
    });
    poll.start(10);
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    if (!ready()) loop.exec();
    return ready();
  };
  // The handler restores a minimized window before requesting activation.
  // This is observable even with the offscreen platform plugin.
  QFile file(path);
  // ProcessMutex leaves this isolated file read-only. Do not count the
  // permission change as a launch (inotify also reports IN_ATTRIB).
  ASSERT_TRUE(watcher->removePath(path));
  ASSERT_TRUE(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
  ASSERT_TRUE(watcher->addPath(path));
  dialog->show();
  QApplication::processEvents();
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    if (i == 3) {
      ASSERT_TRUE(file.remove());
      ASSERT_TRUE(wait_for([&] { return !watcher->files().contains(path); }));
      ASSERT_TRUE(file.open(QIODevice::WriteOnly));
      file.close();
      ASSERT_TRUE(wait_for([&] { return watcher->files().contains(path); }));
      EXPECT_TRUE(watcher->directories().isEmpty());
    }
    dialog->showMinimized();
    QApplication::processEvents();
    ASSERT_TRUE(dialog->isMinimized());
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.close();
    EXPECT_TRUE(wait_for([&] { return !dialog->isMinimized(); }));
  }
}

void CheckDialogTeardown() {
  const auto saved = QApplication::palette();
  for (int i = 0; i < 20; ++i) {
    {
      ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
      dialog.show();
      dialog.close();
    }
    QPalette palette = saved;
    palette.setColor(QPalette::Window, i % 2 == 0 ? Qt::black : Qt::white);
    QApplication::setPalette(palette);
    QEvent change(QEvent::ApplicationPaletteChange);
    QApplication::sendEvent(qApp, &change);
    QApplication::processEvents();
  }
  QApplication::setPalette(saved);
}

void CheckSharedSettings(LocalConfigClientFactory& factory) {
  ASSERT_NO_FATAL_FAILURE(CheckStepButtons());
  ASSERT_NO_FATAL_FAILURE(CheckLockNotifications());
  ASSERT_NO_FATAL_FAILURE(CheckDialogTeardown());
  ASSERT_NO_FATAL_FAILURE(CheckUnedited(factory));
  {
    Config saved = ConfigHandler::GetProductDefaultConfig();
    const Config initial = saved;
    factory.memory = &saved;
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    dialog.findChild<QDialogButtonBox*>("configDialogButtonBox")
        ->button(QDialogButtonBox::Ok)->click();
    factory.memory = nullptr;
    EXPECT_TRUE(google::protobuf::util::MessageDifferencer::Equivalent(initial, saved));
  }
  ASSERT_NO_FATAL_FAILURE(CheckGroups(factory));
  ASSERT_NO_FATAL_FAILURE(CheckResetAndErase(factory));
}

#ifdef __APPLE__
void CheckForms(LocalConfigClientFactory& factory) {
  Config memory = ConfigHandler::GetProductDefaultConfig();
  factory.memory = &memory;
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  auto* edit = dialog.findChild<QPushButton*>("editCharacterForms");
  auto* table = dialog.findChild<QTableWidget*>("characterFormEditor");
  ASSERT_TRUE(edit && table && table->rowCount() > 0);
  const auto before = table->item(0, 2)->text();
  const auto next = before == "Fullwidth" ? "Halfwidth" : "Fullwidth";
  for (bool accept : {false, true}) {
    QTimer::singleShot(0, [&] {
      auto* forms = qobject_cast<QDialog*>(QApplication::activeModalWidget());
      ASSERT_NE(forms, nullptr);
      EXPECT_TRUE(table->isVisible());
      table->item(0, 2)->setText(next);
      if (accept) forms->accept();
      else forms->reject();
    });
    edit->click();
    EXPECT_EQ(table->item(0, 2)->text(), accept ? next : before);
  }
  auto* apply = dialog.findChild<QDialogButtonBox*>("configDialogButtonBox")->button(QDialogButtonBox::Apply);
  ASSERT_TRUE(apply->isEnabled());
  apply->click();
  EXPECT_EQ(memory.character_form_rules(0).conversion_character_form(),
            before == "Fullwidth" ? Config::HALF_WIDTH : Config::FULL_WIDTH);
  factory.memory = nullptr;
}

void CheckStart() {
  for (auto mode : {SettingsStart::kTyping, SettingsStart::kAbout}) {
    SingletonWindowHelper first("settings_test"), second("settings_test");
    auto dialog = CreateSettingsWindow(first, mode, ConfigDialog::LoginItems::kIsolated);
    ASSERT_NE(dialog, nullptr);
    dialog->show();
    QApplication::processEvents();
    auto* nav = dialog->findChild<QListWidget*>("settingsCategories");
    ASSERT_NE(nav, nullptr);
    auto* focus = nav->nextInFocusChain();
    for (int i = 0; i < 3000 && focus != nav; ++i) {
      if (focus->isVisible() && focus->isEnabled() && (focus->focusPolicy() & Qt::TabFocus)) break;
      focus = focus->nextInFocusChain();
    }
    if (mode == SettingsStart::kTyping) EXPECT_EQ(focus->objectName(), "typingCorrectionCheckBox");
    EXPECT_EQ(nav->currentRow(), mode == SettingsStart::kTyping ? 0 : 8);
    EXPECT_EQ(CreateSettingsWindow(second, SettingsStart::kAbout,
                                   ConfigDialog::LoginItems::kIsolated), nullptr);
    EXPECT_EQ(dialog->findChild<QLabel*>("aboutVersion")->text(), about::VersionText());
    auto* model = dialog->findChild<QLabel*>("aboutModel");
    ASSERT_NE(model, nullptr);
    const auto* title = dialog->findChild<QLabel*>("aboutModelTitle");
    ASSERT_NE(title, nullptr);
    const QString separator = title->text() == "AI model" ? ": " : "：";
    QString description = model->text();
    EXPECT_TRUE(description.contains(QStringLiteral("CC\u00a0BY\u2011SA\u00a04.0")));
    description.replace(QChar(0xa0), ' ').replace(QChar(0x2011), '-');
    EXPECT_EQ(title->text() + separator + description, about::ModelText());
    EXPECT_TRUE(model->text().contains("Curren v2 small"));
    QStringList links;
    for (auto* b : dialog->findChildren<QPushButton*>()) {
      if (b->property("destination").isValid()) links << b->property("destination").toString();
    }
    EXPECT_EQ(links.size(), 3);
    EXPECT_TRUE(links.contains("https://note.curren-lumi.blog/mozlumi-download/"));
    EXPECT_TRUE(links.contains("https://github.com/Curren-Lumi-Project/mozlumi"));
    EXPECT_TRUE(links.contains(about::ReplaceString("file://credits_en.html")));
    EXPECT_TRUE(QFileInfo::exists(QUrl(links.last()).toLocalFile()));
  }
}

void CheckAppearance(LocalConfigClientFactory& factory) {
  for (bool ruby : {false, true}) {
    for (int action : {0, 1, 2, 3}) {  // No edit, Cancel, OK, Apply.
      Config saved = ConfigHandler::GetProductDefaultConfig();
      saved.set_show_live_conversion_ruby_window(ruby);
      saved.set_ruby_window_horizontal_padding(12);
      saved.set_candidate_window_size_percent(100);
      // Use the dialog's serialized defaults as the baseline. An untouched
      // save materializes optional fields, including the default palettes.
      factory.memory = &saved;
      {
        ConfigDialog initial(ConfigDialog::LoginItems::kIsolated);
        initial.findChild<QDialogButtonBox*>("configDialogButtonBox")
            ->button(QDialogButtonBox::Ok)->click();
      }
      ASSERT_EQ(saved.show_live_conversion_ruby_window(), ruby);
      ASSERT_EQ(saved.ruby_window_horizontal_padding(), 12);
      const Config original = saved;
      ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
      auto* nav = dialog.findChild<QListWidget*>("settingsCategories");
      dialog.show();
      nav->setCurrentRow(6);
      auto* home = dialog.findChild<QScrollArea*>("appearancePage");
      auto* size = dialog.findChild<QSpinBox*>("candidateWindowSizePercentSpinBox");
      ASSERT_TRUE(size && home && home->isVisible());
      for (const QString& id : {"candidate", "suggest", "ruby", "status"}) {
        auto* change = dialog.findChild<QPushButton*>(id + "Change");
        auto* back = dialog.findChild<QPushButton*>(id + "Back");
        ASSERT_TRUE(change && back);
        ASSERT_EQ(change->isVisible(), id != "ruby" || ruby);
        if (!change->isVisible()) continue;
        change->click();
        ASSERT_TRUE(back->isVisible());
        EXPECT_FALSE(home->isVisible());
        if (action != 0 && id == "candidate") size->setValue(120);
        back->click();
        EXPECT_TRUE(home->isVisible());
        EXPECT_TRUE(google::protobuf::util::MessageDifferencer::Equals(saved, original));
        change->click();
        nav->setCurrentRow(2);
        nav->setCurrentRow(6);
        EXPECT_TRUE(home->isVisible());
        EXPECT_EQ(size->value(), action == 0 ? 100 : 120);
      }
      auto* buttons = dialog.findChild<QDialogButtonBox*>("configDialogButtonBox");
      buttons->button(action == 1 ? QDialogButtonBox::Cancel :
                      action == 3 ? QDialogButtonBox::Apply : QDialogButtonBox::Ok)->click();
      factory.memory = nullptr;
      auto expected = original;
      if (action >= 2) expected.set_candidate_window_size_percent(120);
      google::protobuf::util::MessageDifferencer diff;
      std::string changes;
      diff.ReportDifferencesToString(&changes);
      EXPECT_TRUE(diff.Compare(expected, saved)) << changes;
    }
  }
}

void SaveDoubleSize(QWidget* widget, const QString& file) {
  QPixmap pix(widget->size() * 2);
  pix.setDevicePixelRatio(2);
  pix.fill(widget->palette().color(QPalette::Window));
  widget->render(&pix);
  ASSERT_TRUE(pix.save(file));
}

void CheckEditors(ConfigDialog& dialog, const QString& root, const QString& base) {
  for (const QString& id : {"candidate", "suggest", "ruby", "status"}) {
    auto* change = dialog.findChild<QPushButton*>(id + "Change");
    auto* back = dialog.findChild<QPushButton*>(id + "Back");
    ASSERT_TRUE(change && back && change->isVisible());
    change->click();
    for (int j = 0; j < 3; ++j) QApplication::processEvents();
    const auto areas = back->parentWidget()->findChildren<QScrollArea*>();
    ASSERT_EQ(areas.size(), 1);
    auto* area = areas.first();
    SCOPED_TRACE(id.toStdString());
    EXPECT_EQ(area->horizontalScrollBar()->maximum(), 0);
    auto* preview = dialog.findChild<QWidget*>(
        id == "status" ? QString("conversionStatusLivePreview") :
                         id + "WindowAppearancePreview");
    ASSERT_TRUE(preview && preview->isVisible());
    const auto position = preview->mapTo(&dialog, QPoint());
    for (auto* button : area->widget()->findChildren<QPushButton*>()) {
      if (button->property("rgb").isValid()) {
        EXPECT_FALSE(button->property("settingsAction").toBool());
        EXPECT_FALSE(button->property("shadowDirection").toBool());
      }
    }
    if (!root.isEmpty()) {
      const auto path = QDir(root).filePath(base + "-" + id);
      ASSERT_TRUE(dialog.grab().save(path + ".png"));
      ASSERT_TRUE(area->widget()->grab().save(path + "-content.png"));
      if (id == "status") {
        auto* enabled = dialog.findChild<QCheckBox*>("conversionStatusEnabledCheckBox");
        ASSERT_NE(enabled, nullptr);
        const bool checked = enabled->isChecked();
        enabled->setChecked(false);
        QApplication::processEvents();
        EXPECT_TRUE(dialog.grab().save(path + "-disabled.png"));
        EXPECT_TRUE(area->widget()->grab().save(path + "-disabled-content.png"));
        SaveDoubleSize(area->widget(), path + "-disabled-content-2x.png");
        enabled->setChecked(checked);
      }
    }
    area->verticalScrollBar()->setValue(area->verticalScrollBar()->maximum());
    QApplication::processEvents();
    EXPECT_EQ(preview->mapTo(&dialog, QPoint()), position);
    back->click();
  }
}

void CheckPages() {
  const auto output = qEnvironmentVariable("MOZLUMI_SETTINGS_SHOTS");
  const auto palette = QApplication::palette();
  const QLocale locale;
  for (const QString& lang : {QString("ja"), QString("en")}) {
    QLocale::setDefault(QLocale(lang));
    QTranslator tr, config, about, keymap;
    auto install = [&lang](QTranslator& t, QString name) {
      ASSERT_TRUE(t.load(":/" + name + "_" + lang + ".qm"));
      QApplication::installTranslator(&t);
    };
    install(tr, "tr");
    install(config, "config_dialog");
    install(about, "about_dialog");
    if (!output.isEmpty()) {
      ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig());
      ConfigDialog defaults(ConfigDialog::LoginItems::kIsolated);
      defaults.findChild<QListWidget*>("settingsCategories")->setCurrentRow(6);
      defaults.show();
      QApplication::processEvents();
      EXPECT_FALSE(defaults.findChild<QPushButton*>("rubyChange")->isVisible());
      EXPECT_TRUE(defaults.grab().save(QDir(output).filePath(lang + "-default-appearance.png")));
    }
    auto config_with_ruby = ConfigHandler::GetProductDefaultConfig();
    config_with_ruby.set_show_live_conversion_ruby_window(true);
    ConfigHandler::SetConfig(config_with_ruby);
    install(keymap, "keymap");
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    auto* nav = dialog.findChild<QListWidget*>("settingsCategories");
    auto* pages = dialog.findChild<QStackedWidget*>("settingsPages");
    ASSERT_EQ(nav->count(), 9);
    dialog.show();
    const auto buttons = dialog.findChildren<QToolButton*>();
    for (auto* b : buttons) {
      if (b->property("disclosure").toBool()) EXPECT_FALSE(b->isChecked());
    }
    for (QString variant : {"light", "dark", "open", "small"}) {
      const bool small = variant == "small";
      const bool dark = variant == "dark";
      const bool expanded = variant == "open" || small;
      dialog.resize(small ? QSize(760,560) : QSize(900,700));
      QPalette theme = dark ? QPalette(QColor("#35312f")) : QPalette(QColor("#efece8"));
      theme.setColor(QPalette::Window, QColor(dark ? "#1f1d1b" : "#f7f5f3"));
      QApplication::setPalette(theme);
      for (auto* b : buttons) {
        if (b->property("disclosure").toBool()) b->setChecked(expanded);
      }
      QApplication::processEvents();
      EXPECT_TRUE(dialog.styleSheet().contains(dark ? "#1f1d1b" : "#f7f5f3"));
      for (int i = 0; i < nav->count(); ++i) {
        nav->setCurrentRow(i);
        auto* page = pages->currentWidget();
        const QString id = nav->currentItem()->data(Qt::UserRole).toString();
        const QString base = lang + "-" + variant + "-" + id;
        SCOPED_TRACE(base.toStdString());
        auto* area = qobject_cast<QScrollArea*>(page);
        if (!area) area = page->findChild<QScrollArea*>("appearancePage");
        ASSERT_NE(area, nullptr);
        for (int j = 0; j < 3; ++j) QApplication::processEvents();
        area->verticalScrollBar()->setValue(0);
        if (!expanded && (id == "input" || id == "prediction")) {
          bool checked = false;
          QTimer::singleShot(0, &dialog, [&] {
            auto* sub = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!sub) return;
            auto* buttons = sub->findChild<QDialogButtonBox*>();
            if (buttons && buttons->button(QDialogButtonBox::Cancel)) {
              EXPECT_EQ(buttons->button(QDialogButtonBox::Cancel)->text(),
                        lang == "ja" ? QString("キャンセル") : QString("Cancel"));
              checked = true;
            }
            if (!output.isEmpty()) {
              QApplication::processEvents();
              const auto path = QDir(output).filePath(base + "-dialog");
              EXPECT_TRUE(sub->grab().save(path + ".png"));
              if (auto* all = sub->findChild<QCheckBox*>("eraseAll")) {
                all->click();
                QApplication::processEvents();
                EXPECT_TRUE(sub->grab().save(path + "-all.png"));
              }
            }
            sub->reject();
          });
          dialog.findChild<QPushButton*>(
              id == "input" ? "editCharacterForms" : "chooseHistory")->click();
          EXPECT_TRUE(checked);
        }
        if (id == "appearance") {
          ASSERT_NO_FATAL_FAILURE(CheckEditors(dialog, output, base));
        }
        EXPECT_EQ(area->horizontalScrollBar()->maximum(), 0);
        EXPECT_EQ(dialog.size(), small ? QSize(760,560) : QSize(900,700));
        if (small && i == 0) {
          auto* typo = dialog.findChild<QCheckBox*>("typingCorrectionCheckBox");
          EXPECT_FALSE(typo->accessibleName().isEmpty());
          for (auto* label : page->findChildren<QLabel*>()) {
            if (label->buddy() != typo) continue;
            bool before = typo->isChecked();
            QMouseEvent click(QEvent::MouseButtonRelease, QPointF(2,2), QPointF(2,2),
                              Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(label, &click);
            EXPECT_NE(before, typo->isChecked());
            typo->click();
          }
        }
        if (expanded) {
          const char* controls[] = {
              "typingCorrectionCheckBox typoCorrectionStrengthComboBox typoLearningCheckBox typoSuggestionCheckBox typoConversionCheckBox typoEnterCheckBox",
              "aiConversionCheckBox aiPlacement enterCommitCandidateComboBox zenzContextAcrossAppsCheckBox aiLearning editZenzFeedbackButton zenzLiveCorrectionProfileLineEdit zenzLiveCorrectionTopicLineEdit zenzLiveCorrectionStyleLineEdit zenzLiveCorrectionSettingsLineEdit zenzLiveCorrectionRightContextCheckBox zenzLiveCorrectionRightContextLengthSpinBox zenzSuppressEmojiChangesCheckBox zenzStrictReadingPreservationCheckBox zenzFeedbackRecordingCheckBox zenzFeedbackReuseCheckBox zenzMozcHistoryLearningCheckBox zenzFeedbackAutoBlockCheckBox zenzFeedbackAutoBlockRejectThresholdSpinBox zenzFeedbackAutoBlockMinimumRejectPercentageSpinBox zenzFeedbackMinKeyLengthCheckBox zenzFeedbackMinKeyLengthSpinBox",
              "inputModeComboBox punctuationsSettingComboBox symbolsSettingComboBox punctuationAction spaceCharacterFormComboBox numpadCharacterFormComboBox yenSignComboBox editCharacterForms shiftKeyModeSwitchComboBox autoSwitchCompositionMode useJapaneseLayout",
              "predictionsEnabled suggestionsSizeSpinBox historySuggestCheckBox dictionarySuggestCheckBox realtimeConversionCheckBox historyLearningLevelComboBox chooseHistory incognitoModeCheckBox",
              "editUserDictionaryButton dictionaryPack1 dictionaryPack2 dictionaryPack3 dictionaryPack4 dictionaryPack5 dictionaryPack6 dictionaryPack7 dictionaryPack8 dictionaryPack9 dictionaryPack10 dictionaryPack11 localUsageDictionaryCheckBox singleKanjiConversionCheckBox symbolConversionCheckBox emoticonConversionCheckBox t13nConversionCheckBox zipcodeConversionCheckBox spellingCorrectionCheckBox calculatorCheckBox numberConversionCheckBox dateConversionCheckBox emojiConversionCheckBox",
              "keymapSettingComboBox editKeymapButton editRomanTableButton showCandidateWindowOnInitialConversionCheckBox selectionShortcutModeComboBox candidateShortcutOnlyAfterMoveCheckBox ignoreNumpadCandidateShortcutCheckBox",
              "candidateChange suggestChange rubyChange statusChange rendererAppearanceResetButton candidateWindowPositionComboBox candidateWindowGapComboBox",
              "startupCheckBox mozlumiDebugLogCheckBox",
              "updateCheckCheckBox aboutVersion aboutModel"};
          for (auto name : QString::fromLatin1(controls[i]).split(' ')) {
            SCOPED_TRACE(name.toStdString());
            auto widgets = dialog.findChildren<QWidget*>(name);
            ASSERT_EQ(widgets.size(), 1);
            EXPECT_TRUE(widgets.first()->isVisible());
            EXPECT_TRUE(page->isAncestorOf(widgets.first()));
          }
        }
        if (id == "ai" && expanded) {
          for (auto* spin : page->findChildren<QSpinBox*>()) {
            SCOPED_TRACE(spin->objectName().toStdString());
            EXPECT_FALSE(spin->accessibleName().isEmpty());
            EXPECT_GE(spin->minimumWidth(), 160);
            EXPECT_GT(spin->maximumWidth(), 160);
            auto* edit = spin->findChild<QLineEdit*>();
            ASSERT_TRUE(edit);
            const QString text = QString::number(spin->maximum()) + spin->suffix();
            EXPECT_GE(edit->width() - 4, edit->fontMetrics().horizontalAdvance(text));
          }
        }
        if (output.isEmpty()) continue;
        const QDir dir(output);
        ASSERT_TRUE(dialog.grab().save(dir.filePath(base + ".png")));
        if (dark && id == "ai") {
          auto* fold = page->findChild<QToolButton*>("aiDetails");
          fold->setChecked(true);
          for (int j = 0; j < 3; ++j) QApplication::processEvents();
          area->verticalScrollBar()->setValue(area->verticalScrollBar()->maximum());
          QApplication::processEvents();
          ASSERT_GT(area->verticalScrollBar()->maximum(), 0);
          SaveDoubleSize(area, dir.filePath(base + "-controls-2x.png"));
          fold->setChecked(false);
        }
        if (area->verticalScrollBar()->maximum() > 0 && expanded) {
          QPixmap content(area->widget()->size());
          content.fill(theme.color(QPalette::Window));
          area->widget()->render(&content);
          ASSERT_TRUE(content.save(dir.filePath(base + "-content.png")));
        }
      }
    }
    QApplication::setPalette(palette);
  }
  QLocale::setDefault(locale);
  ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig());
}
#endif

void ExpectColors(const ConfigDialog& dialog, bool defaults) {
  for (const SampleColor& sample : kColors) {
    SCOPED_TRACE(sample.button);
    auto* button = dialog.findChild<QPushButton*>(sample.button);
    ASSERT_NE(button, nullptr);
    EXPECT_EQ(button->property("rgb").toUInt(),
              defaults ? sample.default_color : sample.test_color);
  }
}

void ChooseColor(ConfigDialog& dialog, const SampleColor& sample) {
  auto* button = dialog.findChild<QPushButton*>(sample.button);
  ASSERT_NE(button, nullptr);
  QTimer::singleShot(0, [&] {
    auto* picker =
        qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
    ASSERT_NE(picker, nullptr);
    picker->setCurrentColor(QColor::fromRgb(sample.test_color));
    picker->accept();
  });
  button->click();
  EXPECT_EQ(button->property("rgb").toUInt(), sample.test_color);
}

void Apply(ConfigDialog& dialog) {
  auto* buttons =
      dialog.findChild<QDialogButtonBox*>("configDialogButtonBox");
  ASSERT_NE(buttons, nullptr);
  auto* apply = buttons->button(QDialogButtonBox::Apply);
  ASSERT_NE(apply, nullptr);
  ASSERT_TRUE(apply->isEnabled());
  apply->click();
  EXPECT_FALSE(apply->isEnabled());
}

void CheckDictionaryPacks() {
  Config legacy = ConfigHandler::GetProductDefaultConfig();
  legacy.clear_enabled_dictionary_packs();
  legacy.set_incognito_mode(true);
  ConfigHandler::SetConfig(legacy);
  {
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    auto* box = dialog.findChild<QCheckBox*>("dictionaryPack4");
    ASSERT_NE(box, nullptr);
    auto* group = dialog.findChild<QWidget*>("dictionaryPacksGroup");
    ASSERT_NE(group, nullptr);
    EXPECT_TRUE(group->findChildren<QScrollArea*>().isEmpty());
    for (int number = 1; number <= 11; ++number) {
      auto* pack = group->findChild<QCheckBox*>(
          QStringLiteral("dictionaryPack%1").arg(number));
      ASSERT_NE(pack, nullptr);
      EXPECT_FALSE(pack->isChecked());
    }
    box->click();
    ASSERT_NO_FATAL_FAILURE(Apply(dialog));
    ConfigHandler::Reload();
    const auto saved = ConfigHandler::GetSharedConfig();
    EXPECT_EQ(saved->enabled_dictionary_packs(), 1ULL << 4);
    EXPECT_TRUE(saved->incognito_mode());
  }
  legacy.set_enabled_dictionary_packs((1ULL << 63) | (1ULL << 4));
  ConfigHandler::SetConfig(legacy);
  {
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    auto* box = dialog.findChild<QCheckBox*>("dictionaryPack4");
    ASSERT_NE(box, nullptr);
    EXPECT_TRUE(box->isChecked());
    box->click();
    ASSERT_NO_FATAL_FAILURE(Apply(dialog));
    ConfigHandler::Reload();
    EXPECT_EQ(ConfigHandler::GetSharedConfig()->enabled_dictionary_packs(),
              1ULL << 63);
  }
  ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig());
}

// Exercise the same editor in both the scrollable and Linux layouts.
void CheckCandidatePlacement() {
  Config original = ConfigHandler::GetProductDefaultConfig();
  original.set_candidate_window_gap_percent(37);
  ConfigHandler::SetConfig(original);
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  auto* appearance = dialog.findChild<QWidget*>("appearancePages");
  ASSERT_NE(appearance, nullptr);
  auto* nav = dialog.findChild<QListWidget*>("settingsCategories");
  ASSERT_NE(nav, nullptr);
  nav->setCurrentRow(6);
  auto* position = dialog.findChild<QComboBox*>("candidateWindowPositionComboBox");
  auto* gap = dialog.findChild<QComboBox*>("candidateWindowGapComboBox");
  auto* hint = dialog.findChild<QLabel*>("candidateWindowPositionHint");
  auto* reset = dialog.findChild<QPushButton*>("rendererAppearanceResetButton");
  ASSERT_NE(position, nullptr);
  ASSERT_NE(gap, nullptr);
  ASSERT_NE(hint, nullptr);
  ASSERT_NE(reset, nullptr);
  ASSERT_EQ(position->count(), 2);
  ASSERT_EQ(gap->count(), 4);
  dialog.resize(800, 710);
  dialog.show();
  QApplication::processEvents();
  ASSERT_TRUE(position->isVisible());
  ASSERT_TRUE(gap->isVisible());
  ASSERT_TRUE(hint->isVisible());
  EXPECT_EQ(position->currentData().toInt(), 0);
  EXPECT_EQ(gap->currentData().toInt(), 25);
  const auto below = hint->text();
  EXPECT_FALSE(below.isEmpty());
  const auto capture = [&](const QString& name) {
    if (!qEnvironmentVariableIsSet("MOZLUMI_CAPTURE_PLACEMENT")) return;
    const QDir output(qEnvironmentVariable("TEST_UNDECLARED_OUTPUTS_DIR"));
    for (int width : {600, 920}) {
      dialog.resize(width, 710);
      QApplication::processEvents();
      const auto image = dialog.grab();
      EXPECT_GE(hint->height(), hint->heightForWidth(hint->width()));
      ASSERT_TRUE(image.save(output.filePath(
          name + "-" + QString::number(dialog.width()) + ".png")));
    }
  };
  position->setCurrentIndex(1);
  EXPECT_NE(hint->text(), below);
  ASSERT_NO_FATAL_FAILURE(Apply(dialog));
  ConfigHandler::Reload();
  auto saved = ConfigHandler::GetSharedConfig();
  EXPECT_EQ(saved->candidate_window_position(), Config::CANDIDATE_WINDOW_PREFER_ABOVE);
  EXPECT_EQ(saved->candidate_window_gap_percent(), 37u);
  for (int value : {50, 100, 0, 25}) {
    gap->setCurrentIndex(gap->findData(value));
    ASSERT_NO_FATAL_FAILURE(Apply(dialog));
    ConfigHandler::Reload();
    EXPECT_EQ(ConfigHandler::GetSharedConfig()->candidate_window_gap_percent(),
              static_cast<uint32_t>(value));
    if (value == 50) capture("above-half");
  }
  {
    ConfigDialog reopened(ConfigDialog::LoginItems::kIsolated);
    auto* restored = reopened.findChild<QComboBox*>("candidateWindowPositionComboBox");
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->currentData().toInt(), 1);
  }
  reset->click();
  EXPECT_EQ(position->currentData().toInt(), 0);
  EXPECT_EQ(gap->currentData().toInt(), 0);
  EXPECT_EQ(hint->text(), below);
  ASSERT_NO_FATAL_FAILURE(Apply(dialog));
  ConfigHandler::Reload();
  saved = ConfigHandler::GetSharedConfig();
  EXPECT_EQ(saved->candidate_window_position(), Config::CANDIDATE_WINDOW_PREFER_BELOW);
  EXPECT_EQ(saved->candidate_window_gap_percent(), 0u);
  capture("below-default");
  dialog.hide();
  original.set_candidate_window_gap_percent(0xffffffffu);
  ConfigHandler::SetConfig(original);
  ConfigDialog custom(ConfigDialog::LoginItems::kIsolated);
  auto* nearest = custom.findChild<QComboBox*>("candidateWindowGapComboBox");
  ASSERT_NE(nearest, nullptr);
  EXPECT_EQ(nearest->currentData().toInt(), 100);
  ConfigHandler::SetConfig(ConfigHandler::GetProductDefaultConfig());
}

void CapturePreviews(ConfigDialog& dialog, const QString& output_dir) {
  QDir output(output_dir);
  ASSERT_TRUE(output.exists());
  auto* appearance = dialog.findChild<QWidget*>("appearancePages");
  auto* section =
      dialog.findChild<QWidget*>("conversionStatusAppearanceGroupBox");
  auto* preset = dialog.findChild<QComboBox*>("conversionStatusPresetComboBox");
  auto* label = dialog.findChild<QComboBox*>("conversionStatusLabelComboBox");
  auto* shape = dialog.findChild<QComboBox*>("conversionStatusShapeComboBox");
  auto* apply =
      dialog.findChild<QPushButton*>("conversionStatusApplyPresetButton");
  ASSERT_NE(appearance, nullptr);
  ASSERT_NE(section, nullptr);
  ASSERT_NE(preset, nullptr);
  ASSERT_NE(label, nullptr);
  ASSERT_NE(shape, nullptr);
  ASSERT_NE(apply, nullptr);
  auto* nav = dialog.findChild<QListWidget*>("settingsCategories");
  ASSERT_NE(nav, nullptr);
  nav->setCurrentRow(6);
  dialog.findChild<QPushButton*>("statusChange")->click();
  dialog.show();
  const QPalette light = QApplication::palette();
  for (const bool dark : {false, true}) {
    QPalette palette = light;
    if (dark) {
      palette.setColor(QPalette::Window, QColor("#292c33"));
      palette.setColor(QPalette::Base, QColor("#202329"));
      palette.setColor(QPalette::AlternateBase, QColor("#282b32"));
      palette.setColor(QPalette::Button, QColor("#383c45"));
      palette.setColor(QPalette::WindowText, QColor("#edf0f5"));
      palette.setColor(QPalette::Text, QColor("#edf0f5"));
      palette.setColor(QPalette::ButtonText, QColor("#edf0f5"));
    }
    QApplication::setPalette(palette);
    for (const int width : {600, 1040}) {
      dialog.resize(width, 840);
      for (int index = 0; index < 3; ++index) {
        for (int display : std::initializer_list<int>{
                 -1, Config::CONVERSION_STATUS_FULL_LABEL,
                 Config::CONVERSION_STATUS_SYMBOL, Config::CONVERSION_STATUS_COLOR_ONLY}) {
          preset->setCurrentIndex(preset->findData(index));
          ASSERT_TRUE(apply->isEnabled());
          apply->click();
          if (display >= 0) {
            // A circle in name mode intentionally draws a symbol. Also capture
            // actual name mode on a pill using the same preset's appearance.
            if (display == Config::CONVERSION_STATUS_FULL_LABEL &&
                shape->currentData().toInt() == Config::CONVERSION_STATUS_CIRCLE) {
              shape->setCurrentIndex(shape->findData(
                  static_cast<int>(Config::CONVERSION_STATUS_PILL)));
            }
            label->setCurrentIndex(label->findData(display));
          }
          QApplication::processEvents();
          const auto image = section->grab();
          ASSERT_FALSE(image.isNull());
          const QString name = QString("%1-%2-%3-preset%4-mode%5.png")
                                   .arg(dark ? "dark" : "light")
                                   .arg(width)
                                   .arg(section->width())
                                   .arg(index)
                                   .arg(display);
          ASSERT_TRUE(image.save(output.filePath(name)));
        }
      }
    }
  }
  QApplication::setPalette(light);
}

using ConversionStatusConfigTest = testing::TestWithTempUserProfile;

#if defined(__linux__)
TEST_F(ConversionStatusConfigTest, LinuxOnlyOffersAvailableFeatures) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  int argc = 1;
  char program[] = "linux_config_dialog_test";
  char* argv[] = {program, nullptr};
  QApplication app(argc, argv);
  LocalConfigClientFactory factory;
  ASSERT_NO_FATAL_FAILURE(CheckToggle());
  ASSERT_NO_FATAL_FAILURE(CheckSharedSettings(factory));
  ASSERT_NO_FATAL_FAILURE(CheckDictionaryPacks());
  ASSERT_NO_FATAL_FAILURE(CheckCandidatePlacement());
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  dialog.show();
  dialog.findChild<QListWidget*>("settingsCategories")->setCurrentRow(6);
  EXPECT_EQ(dialog.findChild<QPushButton*>("rubyChange"), nullptr);
  for (const QString& id : {"candidate", "suggest", "status"}) {
    auto* change = dialog.findChild<QPushButton*>(id + "Change");
    auto* back = dialog.findChild<QPushButton*>(id + "Back");
    ASSERT_TRUE(change && change->isVisible() && back);
    change->click();
    ASSERT_TRUE(back->isVisible());
    back->click();
    EXPECT_TRUE(change->isVisible());
  }
  for (const char* name : {"aiConversionCheckBox", "aiPlacement", "aiLearning",
                           "enterCommitCandidateComboBox", "editZenzFeedbackButton",
                           "zenzLiveCorrectionTopicLineEdit"}) {
    SCOPED_TRACE(name);
    QWidget* control = dialog.findChild<QWidget*>(QString::fromLatin1(name));
    ASSERT_NE(control, nullptr);
    EXPECT_FALSE(control->isHidden());
    if (!zenz::HasZenzCpu()) EXPECT_FALSE(control->isEnabled());
  }
  for (const char* name : {"aiConversionCheckBox", "editZenzFeedbackButton"}) {
    auto* control = dialog.findChild<QWidget*>(QString::fromLatin1(name));
    ASSERT_NE(control, nullptr);
    EXPECT_EQ(control->isEnabled(), zenz::HasZenzCpu());
  }
  {
    auto* update = dialog.findChild<QWidget*>("updateCheckCheckBox");
    ASSERT_NE(update, nullptr);
    EXPECT_FALSE(update->isHidden());
    auto* ai = dialog.findChild<QCheckBox*>("aiConversionCheckBox");
    ASSERT_NE(ai, nullptr);
    EXPECT_FALSE(ai->text().contains("Option+Tab"));
    EXPECT_FALSE(ai->toolTip().contains("Option+Tab"));
    EXPECT_TRUE(ai->toolTip().contains("Ctrl+Tab"));
    for (auto* label : dialog.findChildren<QLabel*>())
      EXPECT_FALSE(label->text().contains("Option+Tab"));
    ASSERT_NE(dialog.findChild<QWidget*>("conversionStatusEnabledCheckBox"), nullptr);
  }
  for (const char* name : {"typingCorrectionCheckBox", "typoConversionCheckBox"}) {
    SCOPED_TRACE(name);
    QWidget* control = dialog.findChild<QWidget*>(QString::fromLatin1(name));
    ASSERT_NE(control, nullptr);
    EXPECT_FALSE(control->isHidden());
    EXPECT_TRUE(control->isEnabled());
  }
}
#else
TEST_F(ConversionStatusConfigTest, ColorsRoundTrip) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  const auto plugin = qgetenv("MOZLUMI_QT_OFFSCREEN_PLUGIN");
  ASSERT_FALSE(plugin.isEmpty());
  qputenv("QT_QPA_PLATFORM_PLUGIN_PATH",
          QFileInfo(QString::fromLocal8Bit(plugin)).absolutePath().toLocal8Bit());
  QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  int argc = 1;
  char program[] = "conversion_status_config_test";
  char* argv[] = {program, nullptr};
  QApplication app(argc, argv);
  LocalConfigClientFactory factory;
  ASSERT_NO_FATAL_FAILURE(CheckToggle());
#ifdef __APPLE__
  LoadTranslations();
  app.setStyle("Fusion");
  app.setFont(QFont("Hiragino Sans"));
  ASSERT_NO_FATAL_FAILURE(CheckForms(factory));
  ASSERT_NO_FATAL_FAILURE(CheckStart());
  ASSERT_NO_FATAL_FAILURE(CheckAppearance(factory));
  ASSERT_NO_FATAL_FAILURE(CheckPages());
  ASSERT_NO_FATAL_FAILURE(CheckSharedSettings(factory));
#endif
  ASSERT_NO_FATAL_FAILURE(CheckDictionaryPacks());
  ASSERT_NO_FATAL_FAILURE(CheckCandidatePlacement());

  // A file from a prior build has the existing colors and geometry, but no
  // explicit entries for the three colors now exposed by the editor.
  Config legacy = ConfigHandler::GetProductDefaultConfig();
  Style* old_style = legacy.mutable_conversion_status_indicator_style();
  old_style->set_mozc_color(0x123456);
  old_style->set_zenz_pending_color(0x234567);
  old_style->set_width(93);
  old_style->set_shape(Config::CONVERSION_STATUS_CIRCLE);
  ConfigHandler::SetConfig(legacy);

  {
    ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
    ASSERT_NO_FATAL_FAILURE(ExpectColors(dialog, true));
    for (const SampleColor& sample : kColors) {
      ASSERT_NO_FATAL_FAILURE(ChooseColor(dialog, sample));
    }
    ASSERT_NO_FATAL_FAILURE(Apply(dialog));
  }

  ConfigHandler::Reload();
  const auto read = ConfigHandler::GetSharedConfig();
  const Style& saved = read->conversion_status_indicator_style();
  EXPECT_EQ(saved.mozc_color(), 0x123456u);
  EXPECT_EQ(saved.zenz_pending_color(), 0x234567u);
  EXPECT_EQ(saved.width(), 93u);
  EXPECT_EQ(saved.shape(), Config::CONVERSION_STATUS_CIRCLE);
  for (const auto& color : kColors) EXPECT_EQ((saved.*color.read)(), color.test_color);

  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  ASSERT_NO_FATAL_FAILURE(ExpectColors(dialog, false));
  auto* preset = dialog.findChild<QComboBox*>("conversionStatusPresetComboBox");
  auto* apply = dialog.findChild<QPushButton*>("conversionStatusApplyPresetButton");
  ASSERT_NE(preset, nullptr);
  ASSERT_NE(apply, nullptr);
  for (int value = 0; value < 3; ++value) {
    preset->setCurrentIndex(preset->findData(value));
    ASSERT_TRUE(apply->isEnabled());
    apply->click();
    EXPECT_EQ(preset->currentData().toInt(), value);
    ASSERT_NO_FATAL_FAILURE(ExpectColors(dialog, true));
  }
  // Reload the persisted custom colors, then exercise the actual reset button.
  ConfigDialog reloaded(ConfigDialog::LoginItems::kIsolated);
  ASSERT_NO_FATAL_FAILURE(ExpectColors(reloaded, false));
  auto* position = reloaded.findChild<QComboBox*>("candidateWindowPositionComboBox");
  auto* gap = reloaded.findChild<QComboBox*>("candidateWindowGapComboBox");
  ASSERT_NE(position, nullptr);
  ASSERT_NE(gap, nullptr);
  position->setCurrentIndex(1);
  gap->setCurrentIndex(3);
  auto* reset = reloaded.findChild<QPushButton*>("resetToDefaultsButton");
  ASSERT_NE(reset, nullptr);
  QTimer::singleShot(0, [] {
    auto* message = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    ASSERT_NE(message, nullptr);
    message->button(QMessageBox::Ok)->click();
  });
  reset->click();
  ASSERT_NO_FATAL_FAILURE(ExpectColors(reloaded, true));
  ASSERT_NO_FATAL_FAILURE(Apply(reloaded));
  ConfigHandler::Reload();
  const auto defaults = ConfigHandler::GetSharedConfig();
  EXPECT_EQ(position->currentData().toInt(), 0);
  EXPECT_EQ(gap->currentData().toInt(), 0);
  EXPECT_EQ(defaults->candidate_window_position(), Config::CANDIDATE_WINDOW_PREFER_BELOW);
  EXPECT_EQ(defaults->candidate_window_gap_percent(), 0u);
  for (const auto& color : kColors) {
    EXPECT_EQ((defaults->conversion_status_indicator_style().*color.read)(),
              color.default_color);
  }

  auto* reset_preset = reloaded.findChild<QComboBox*>("conversionStatusPresetComboBox");
  auto* reset_apply =
      reloaded.findChild<QPushButton*>("conversionStatusApplyPresetButton");
  ASSERT_NE(reset_preset, nullptr);
  ASSERT_NE(reset_apply, nullptr);
  for (const auto& color : kColors) {
    ASSERT_EQ(reset_preset->currentData().toInt(), 0);
    ASSERT_NO_FATAL_FAILURE(ChooseColor(reloaded, color));
    EXPECT_EQ(reset_preset->currentData().toInt(), -1);
    reset_preset->setCurrentIndex(reset_preset->findData(0));
    reset_apply->click();
    ASSERT_NO_FATAL_FAILURE(ExpectColors(reloaded, true));
  }

  if (qEnvironmentVariableIsSet("MOZLUMI_CAPTURE_STATUS")) {
    const QDir output(qEnvironmentVariable("TEST_UNDECLARED_OUTPUTS_DIR"));
    ASSERT_TRUE(output.mkpath("status-previews"));
    ASSERT_NO_FATAL_FAILURE(
        CapturePreviews(reloaded, output.filePath("status-previews")));
  }
}

#endif  // __linux__

}  // namespace
}  // namespace mozc::gui
