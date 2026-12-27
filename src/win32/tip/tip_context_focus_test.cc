// Copyright 2026 Curren Lumi Project.
// Use of this source code is governed by a BSD-style license.

#include "win32/tip/tip_context_focus.h"

#include "testing/gunit.h"

namespace mozc::win32::tsf {
namespace {

TEST(TipContextFocusTest, FocusQueryAndDocumentIdentity) {
  int current = 0, other = 0;
  const auto same = [&] {
    return MayUpdateContext(&current, &current, &current);
  };
  const auto different = [&] {
    return MayUpdateContext(&current, &other, &other);
  };
  EXPECT_TRUE(MayUpdateForFocus(false, false, different));
  EXPECT_FALSE(MayUpdateForFocus(true, false, same));
  EXPECT_TRUE(MayUpdateForFocus(true, true, same));
  EXPECT_FALSE(MayUpdateForFocus(true, true, different));
}

TEST(TipContextFocusTest, MatchesBase) {
  int base = 0, top = 0;
  EXPECT_TRUE(MayUpdateContext(&base, &base, &base));
  EXPECT_TRUE(MayUpdateContext(&base, &base, &top));
}

TEST(TipContextFocusTest, MismatchedDocument) {
  int previous = 0, base = 0, top = 0;
  EXPECT_FALSE(MayUpdateContext(&previous, &base, &top));
  EXPECT_FALSE(MayUpdateContext(&previous, &base, &base));
}

TEST(TipContextFocusTest, MatchesOnlyTop) {
  int base = 0, top = 0;
  EXPECT_TRUE(MayUpdateContext(&top, &base, &top));
}

TEST(TipContextFocusTest, UnknownFocusDoesNotSuppressCommand) {
  int current = 0, other = 0;
  EXPECT_TRUE(MayUpdateContext(&current, nullptr, nullptr));
  EXPECT_TRUE(MayUpdateContext(&current, &other, nullptr));
  EXPECT_TRUE(MayUpdateContext(&current, nullptr, &other));
  EXPECT_TRUE(MayUpdateContext(nullptr, &other, &other));
}

}  // namespace
}  // namespace mozc::win32::tsf
