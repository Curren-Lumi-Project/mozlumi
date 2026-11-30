// Copyright 2026
// Licensed under the same terms as Mozc.

#import "mac/client_rect_query.h"

#import <Foundation/Foundation.h>

#include <string>

#include "testing/gunit.h"

// Answers firstRectForCharacterRange:actualRange: as an application does.
@interface MozlumiFakeRectClient : NSObject
@property(nonatomic) NSRect answer;
@property(nonatomic) NSRange askedRange;
- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actualRange;
@end

@implementation MozlumiFakeRectClient
- (NSRect)firstRectForCharacterRange:(NSRange)range
                         actualRange:(NSRangePointer)actualRange {
  self.askedRange = range;
  if (actualRange != NULL) {
    *actualRange = NSMakeRange(range.location, 1);
  }
  return self.answer;
}
@end

// Forwards every message to the target, as a client proxy does.
@interface MozlumiForwardingRectProxy : NSProxy
- (instancetype)initWithTarget:(id)target;
@end

@implementation MozlumiForwardingRectProxy {
  id target_;
}

- (instancetype)initWithTarget:(id)target {
  target_ = target;
  return self;
}

- (BOOL)respondsToSelector:(SEL)selector {
  return [target_ respondsToSelector:selector];
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector {
  return [target_ methodSignatureForSelector:selector];
}

- (void)forwardInvocation:(NSInvocation *)invocation {
  [invocation invokeWithTarget:target_];
}
@end

namespace mozc {
namespace mac {
namespace {

TEST(ClientRectQueryTest, AsksTheClient) {
  MozlumiFakeRectClient *client = [[MozlumiFakeRectClient alloc] init];
  client.answer = NSMakeRect(784, 160, 13, 22);
  NSRect rect = NSZeroRect;
  NSRange actual = NSMakeRange(NSNotFound, 0);
  std::string type;
  EXPECT_TRUE(AskFirstRectForCharacterRange(client, NSMakeRange(12, 1), &rect,
                                            &actual, &type));
  EXPECT_TRUE(NSEqualRects(rect, NSMakeRect(784, 160, 13, 22)));
  EXPECT_EQ(client.askedRange.location, NSUInteger{12});
  EXPECT_EQ(client.askedRange.length, NSUInteger{1});
  EXPECT_EQ(actual.location, NSUInteger{12});
  EXPECT_EQ(actual.length, NSUInteger{1});
  EXPECT_FALSE(type.empty());
}

TEST(ClientRectQueryTest, AsksThroughAProxy) {
  MozlumiFakeRectClient *client = [[MozlumiFakeRectClient alloc] init];
  client.answer = NSMakeRect(810, 111, 1, 17);
  MozlumiForwardingRectProxy *proxy =
      [[MozlumiForwardingRectProxy alloc] initWithTarget:client];
  NSRect rect = NSZeroRect;
  EXPECT_TRUE(AskFirstRectForCharacterRange(proxy, NSMakeRange(3, 1), &rect,
                                            nullptr, nullptr));
  EXPECT_TRUE(NSEqualRects(rect, NSMakeRect(810, 111, 1, 17)));
  EXPECT_EQ(client.askedRange.location, NSUInteger{3});
}

TEST(ClientRectQueryTest, DoesNotAskClientsWithoutTheMethod) {
  NSObject *client = [[NSObject alloc] init];
  NSRect rect = NSMakeRect(1, 2, 3, 4);
  std::string type = "old";
  EXPECT_FALSE(AskFirstRectForCharacterRange(client, NSMakeRange(0, 1), &rect,
                                             nullptr, &type));
  EXPECT_TRUE(NSEqualRects(rect, NSZeroRect));
  EXPECT_TRUE(type.empty());
  EXPECT_FALSE(AskFirstRectForCharacterRange(nil, NSMakeRange(0, 1), &rect,
                                             nullptr, nullptr));
  EXPECT_FALSE(AskFirstRectForCharacterRange(client, NSMakeRange(0, 1),
                                             nullptr, nullptr, nullptr));
}

}  // namespace
}  // namespace mac
}  // namespace mozc
