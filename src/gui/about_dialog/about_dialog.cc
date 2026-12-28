// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "gui/about_dialog/about_dialog.h"

#include <QtGui>
#include <algorithm>
#include <memory>

#include "gui/about_dialog/about_details.h"
#include "gui/base/util.h"

namespace mozc {
namespace gui {
namespace {
void SetLabelText(QLabel *label) {
  label->setText(about::ReplaceString(label->text()));
}
}  // namespace

AboutDialog::AboutDialog(QWidget *parent)
    : QDialog(parent), callback_(nullptr) {
  setupUi(this);
  setWindowFlags(Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint);
  setWindowModality(Qt::NonModal);
  QPalette window_palette;
  window_palette.setColor(QPalette::Window, QColor(255, 255, 255));
  window_palette.setColor(QPalette::WindowText, QColor(0, 0, 0));
  setPalette(window_palette);
  setAutoFillBackground(true);
  version_label->setText(about::VersionText());
  GuiUtil::ReplaceWidgetLabels(this);

  QPalette palette;
  palette.setColor(QPalette::Window, QColor(236, 233, 216));
  color_frame->setPalette(palette);
  color_frame->setAutoFillBackground(true);

  // change font size for product name
  QFont font = label->font();
#ifdef _WIN32
  font.setPointSize(22);
#endif  // _WIN32

#ifdef __APPLE__
  font.setPointSize(26);
#endif  // __APPLE__

  label->setFont(font);
#ifdef __APPLE__
  // One point is one pixel on macOS, so the sizes in the .ui file look
  // smaller here than on Windows and Linux.
  const auto set_point_size = [](QLabel *target, int point_size) {
    QFont target_font = target->font();
    target_font.setPointSize(point_size);
    target->setFont(target_font);
  };
  set_point_size(version_label, 14);
  set_point_size(label_6, 12);
  set_point_size(model_label, 12);
  set_point_size(label_credits, 13);
  set_point_size(label_terms, 13);
  // Hiragino descenders reach below the line height that QLabel reserves.
  label_6->setContentsMargins(0, 0, 0, 4);
  model_label->setContentsMargins(0, 0, 0, 4);
  gridLayout_3->setVerticalSpacing(6);
#endif  // __APPLE__

  SetLabelText(label_terms);
  SetLabelText(label_credits);

  const QString model = about::ModelText();
  if (model.isEmpty()) {
    model_label->hide();
  } else {
    model_label->setText(model);
    // The dialog uses fixed geometry. Make room for a single unwrapped line
    // using the actual font metrics and keep the button at the bottom right.
    const int dx = std::max(0, gridLayout_3->sizeHint().width() -
                                   gridLayoutWidget_2->width());
    const int rows = std::max(model_label->sizeHint().height() +
                                  gridLayout_3->verticalSpacing(),
                              gridLayout_3->sizeHint().height() -
                                  gridLayoutWidget_2->height());
    const int dy = rows + std::max(0, gridLayoutWidget_2->geometry().bottom() +
                                         1 - pushButton->y());
    const QSize extra(dx, dy);
    setFixedSize(size() + extra);
    color_frame->resize(color_frame->size() + extra);
    gridLayoutWidget_2->resize(gridLayoutWidget_2->size() + QSize(dx, rows));
    pushButton->move(pushButton->pos() + QPoint(dx, dy));
  }

  product_image_ =
      std::make_unique<QImage>(QLatin1String(":/product_logo.png"));
}

void AboutDialog::paintEvent(QPaintEvent *event) {
  // draw product logo
  QPainter painter(this);
  // Mozlumi: the logo is 512px and is drawn at 128 logical pixels, smoothly,
  // so that it stays sharp on high DPI screens (Windows scaling, Retina).
  constexpr int kLogoSize = 128;
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  const QRect image_rect(0, 0, kLogoSize, kLogoSize);
  // allow clipping on right / bottom borders
  const QRect draw_rect(std::max(5, width() - image_rect.width() - 15),
                        std::max(0, color_frame->y() - image_rect.height()),
                        image_rect.width(), image_rect.height());
  painter.drawImage(draw_rect, *product_image_);
}

void AboutDialog::SetLinkCallback(LinkCallbackInterface *callback) {
  callback_ = callback;
}

void AboutDialog::linkActivated(const QString &link) {
  about::OpenLink(link, callback_);
}

}  // namespace gui
}  // namespace mozc
