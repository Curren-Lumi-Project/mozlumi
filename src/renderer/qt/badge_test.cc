// Exercise the actual transparent Qt window, including the child backing it.
#include "renderer/qt/qt_window_manager.h"

#include <QtWidgets/QApplication>
#include <QtWidgets/QLabel>

#include "config/config_handler.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::renderer {
namespace {
using BadgeTest = testing::TestWithTempUserProfile;

TEST_F(BadgeTest, Pixels) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  int argc = 1;
  char name[] = "badge_test";
  char* argv[] = {name, nullptr};
  QApplication app(argc, argv);
  QtWindowManager manager;
  manager.Initialize();
  using C = config::Config;
  C settings = *config::ConfigHandler::GetSharedConfig();
  settings.set_show_conversion_status_indicator(true);
  auto* style = settings.mutable_conversion_status_indicator_style();
  style->set_height(32);
  style->set_width(120);
  style->set_border_width(2);
  style->set_border_color(0x123456);
  style->set_shape(C::CONVERSION_STATUS_PILL);
  style->set_label(C::CONVERSION_STATUS_FULL_LABEL);
  style->set_opacity_percent(87);
  commands::RendererCommand command;
  command.set_type(commands::RendererCommand::UPDATE);
  command.set_visible(true);
  auto* rect = command.mutable_preedit_rectangle();
  rect->set_left(200);
  rect->set_right(250);
  rect->set_top(150);
  rect->set_bottom(172);
  auto render = [&]() -> QWidget* {
    config::ConfigHandler::SetConfig(settings);
    manager.UpdateLayout(command);
    app.processEvents();
    for (auto* widget : app.topLevelWidgets()) {
      if (widget->isVisible() && widget->windowType() == Qt::ToolTip &&
          widget->testAttribute(Qt::WA_TranslucentBackground)) return widget;
    }
    return nullptr;
  };
  const unsigned colors[] = {style->zenz_color(), style->ai_candidate_color(),
      style->typo_candidate_color(), style->misreading_candidate_color(),
      style->reading_color()};
  auto* output = command.mutable_output();
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    output->Clear();
    output->mutable_preedit()->add_segment()->set_value("あ");
    if (i == 0) output->set_ai_candidate_applied(true);
    if (i == 1) output->set_ai_candidate_available(true);
    if (i == 2) output->set_typing_correction_available(true);
    if (i == 3) output->set_mozlumi_misreading_correction("よみ");
    auto* window = render();
    ASSERT_NE(window, nullptr);
    const QImage image = window->grab().toImage();
    ASSERT_FALSE(image.isNull());
    EXPECT_EQ(image.pixelColor(0, 0).alpha(), 0);
    EXPECT_EQ(image.pixelColor(image.width()/2, 0).rgb(), QColor(0x12,0x34,0x56).rgb());
    int count = 0;
    for (int y = 0; y < image.height(); ++y)
      for (int x = 0; x < image.width(); ++x)
        if (image.pixelColor(x, y) == QColor::fromRgb(colors[i])) ++count;
    EXPECT_GT(count, 50) << "badge background pixels";
    EXPECT_NEAR(window->windowOpacity(), .87, .01);
  }
  output->set_ai_candidate_available(true);
  output->set_ai_candidate_hint(std::string(300, 'W'));
  auto* window = render();
  ASSERT_NE(window, nullptr);
  EXPECT_EQ(window->width(), 360);
  auto* label = window->findChild<QLabel*>();
  ASSERT_NE(label, nullptr);
  EXPECT_TRUE(label->text().endsWith("…") || label->text().endsWith("..."));
  style->set_label(C::CONVERSION_STATUS_SYMBOL);
  ASSERT_NE(render(), nullptr);
  EXPECT_EQ(label->text(), "AI!");
  style->set_label(C::CONVERSION_STATUS_COLOR_ONLY);
  style->set_shape(C::CONVERSION_STATUS_CIRCLE);
  ASSERT_NE(render(), nullptr);
  EXPECT_TRUE(label->text().isEmpty());
  EXPECT_EQ(window->height(), window->width());
  EXPECT_EQ(window->grab().toImage().pixelColor(0, 0).alpha(), 0);
  manager.HideAllWindows();
}
}  // namespace
}  // namespace mozc::renderer
