// Copyright 2026
// Licensed under the same terms as Mozc.

#include "mac/candidate_rectangle.h"

#include "protocol/renderer_command.pb.h"
#include "testing/gunit.h"

namespace mozc::mac {
namespace {

using commands::RendererCommand;

constexpr double kBaseHeight = 1440;

RendererCommand::Rectangle MakeRectangle(int left, int top, int right,
                                         int bottom) {
  RendererCommand::Rectangle rectangle;
  rectangle.set_left(left);
  rectangle.set_top(top);
  rectangle.set_right(right);
  rectangle.set_bottom(bottom);
  return rectangle;
}

void ExpectRectangle(const RendererCommand::Rectangle &rectangle, int left,
                     int top, int right, int bottom) {
  EXPECT_EQ(rectangle.left(), left);
  EXPECT_EQ(rectangle.top(), top);
  EXPECT_EQ(rectangle.right(), right);
  EXPECT_EQ(rectangle.bottom(), bottom);
}

TEST(WidenCandidateRectangleTest, CoversTheLineAbove) {
  // The first answer is about 50 pixels below the line in the second answer.
  RendererCommand::Rectangle rectangle = MakeRectangle(810, 1312, 811, 1329);
  EXPECT_TRUE(WidenCandidateRectangle(784, kBaseHeight - 1280, 13, 22,
                                      kBaseHeight, &rectangle));
  ExpectRectangle(rectangle, 810, 1258, 811, 1329);
}

TEST(WidenCandidateRectangleTest, CoversTheLineBelow) {
  RendererCommand::Rectangle rectangle = MakeRectangle(810, 1258, 811, 1280);
  EXPECT_TRUE(WidenCandidateRectangle(810, kBaseHeight - 1329, 13, 17,
                                      kBaseHeight, &rectangle));
  ExpectRectangle(rectangle, 810, 1258, 811, 1329);
}

TEST(WidenCandidateRectangleTest, KeepsTheSameLine) {
  RendererCommand::Rectangle rectangle = MakeRectangle(810, 1312, 811, 1329);
  EXPECT_FALSE(WidenCandidateRectangle(810, kBaseHeight - 1329, 13, 17,
                                       kBaseHeight, &rectangle));
  ExpectRectangle(rectangle, 810, 1312, 811, 1329);

  // The same line, answered with another height.
  EXPECT_FALSE(WidenCandidateRectangle(810, kBaseHeight - 1332, 13, 27,
                                       kBaseHeight, &rectangle));
  ExpectRectangle(rectangle, 810, 1312, 811, 1329);
}

TEST(WidenCandidateRectangleTest, IgnoresNoAnswer) {
  RendererCommand::Rectangle rectangle = MakeRectangle(810, 1312, 811, 1329);
  EXPECT_FALSE(WidenCandidateRectangle(0, 0, 0, 0, kBaseHeight, &rectangle));
  EXPECT_FALSE(
      WidenCandidateRectangle(784, 160, 13, 0, kBaseHeight, &rectangle));
  EXPECT_FALSE(WidenCandidateRectangle(784, 160, 13, 22, 0, &rectangle));
  EXPECT_FALSE(WidenCandidateRectangle(784, 160, 13, 22, kBaseHeight, nullptr));
  ExpectRectangle(rectangle, 810, 1312, 811, 1329);

  // The first answer is empty.
  RendererCommand::Rectangle empty = MakeRectangle(0, 0, 0, 0);
  EXPECT_FALSE(
      WidenCandidateRectangle(784, 160, 13, 22, kBaseHeight, &empty));
  ExpectRectangle(empty, 0, 0, 0, 0);
}

TEST(WidenCandidateRectangleTest, IgnoresFarAnswers) {
  RendererCommand::Rectangle rectangle = MakeRectangle(810, 1312, 811, 1329);
  // Another place of the screen.
  EXPECT_FALSE(WidenCandidateRectangle(810, kBaseHeight - 900, 13, 17,
                                       kBaseHeight, &rectangle));
  // The whole text field, not a line.
  EXPECT_FALSE(WidenCandidateRectangle(810, kBaseHeight - 1329, 600, 300,
                                       kBaseHeight, &rectangle));
  ExpectRectangle(rectangle, 810, 1312, 811, 1329);
}

}  // namespace
}  // namespace mozc::mac
