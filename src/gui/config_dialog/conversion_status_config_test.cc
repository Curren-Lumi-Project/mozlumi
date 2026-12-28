// Copyright 2026
// Licensed under the same terms as Mozc.

#include <initializer_list>
#include <cstdint>
#include <memory>
#include "google/protobuf/util/message_differencer.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QTimer>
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
#include <QtWidgets/QTabWidget>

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
  // Build 144 already normalizes these values on macOS, including the
  // legacy dark flag and weights between the editor's available steps.
#ifdef __APPLE__
  before.set_use_keyboard_to_change_preedit_method(false);
  before.set_use_dark_mode_candidate_window(false);
  before.set_candidate_window_font_weight(400);
  before.set_suggest_window_font_weight(400);
  before.set_ruby_window_font_weight(400);
#endif
  before.set_use_auto_conversion(false);
  before.set_auto_conversion_key(0);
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
  auto* appearance = dialog.findChild<QWidget*>("inputAppearanceTab");
  ASSERT_NE(appearance, nullptr);
  auto* tabs = qobject_cast<QTabWidget*>(appearance->parentWidget()->parentWidget());
  ASSERT_NE(tabs, nullptr);
  tabs->setCurrentWidget(appearance);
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
  auto* appearance = dialog.findChild<QWidget*>("inputAppearanceTab");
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
  auto* tabs = qobject_cast<QTabWidget*>(appearance->parentWidget()->parentWidget());
  ASSERT_NE(tabs, nullptr);
  tabs->setCurrentWidget(appearance);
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
  ASSERT_NO_FATAL_FAILURE(CheckDictionaryPacks());
  ASSERT_NO_FATAL_FAILURE(CheckCandidatePlacement());
  ConfigDialog dialog(ConfigDialog::LoginItems::kIsolated);
  for (const char* name : {"aiConversionCheckBox", "aiCandidateFirstCheckBox",
                           "aiCandidateAutoFirstCheckBox", "aiAutoFirstStrengthRow",
                           "enterCommitCandidateRow", "editZenzFeedbackButton",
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
    auto* update = dialog.findChild<QWidget*>("updateCheckGroup");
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
  ASSERT_NO_FATAL_FAILURE(CheckUnedited(factory));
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
