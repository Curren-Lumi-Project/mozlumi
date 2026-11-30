// Copyright 2026
// Licensed under the same terms as Mozc.

#import "mac/client_rect_query.h"

#import <Foundation/Foundation.h>

#include <string>

namespace mozc {
namespace mac {
namespace {

bool HasSize(const char *type, NSUInteger size) {
  if (type == nullptr) {
    return false;
  }
  NSUInteger actual = 0;
  NSGetSizeAndAlignment(type, &actual, nullptr);
  return actual == size;
}

}  // namespace

bool AskFirstRectForCharacterRange(id client, NSRange range, NSRect *rect,
                                   NSRange *actual_range,
                                   std::string *return_type) {
  if (rect == nullptr) {
    return false;
  }
  *rect = NSZeroRect;
  if (return_type != nullptr) {
    return_type->clear();
  }
  const SEL selector = @selector(firstRectForCharacterRange:actualRange:);
  if (client == nil || ![client respondsToSelector:selector]) {
    return false;
  }
  NSMethodSignature *signature = [client methodSignatureForSelector:selector];
  if (signature == nil) {
    return false;
  }
  if (return_type != nullptr && signature.methodReturnType != nullptr) {
    *return_type = signature.methodReturnType;
  }
  if (signature.numberOfArguments != 4 ||
      signature.methodReturnLength != sizeof(NSRect) ||
      !HasSize([signature getArgumentTypeAtIndex:2], sizeof(NSRange)) ||
      !HasSize([signature getArgumentTypeAtIndex:3], sizeof(NSRange *))) {
    return false;
  }

  NSInvocation *invocation =
      [NSInvocation invocationWithMethodSignature:signature];
  invocation.selector = selector;
  NSRange argument = range;
  [invocation setArgument:&argument atIndex:2];
  NSRange actual = NSMakeRange(NSNotFound, 0);
  NSRange *actual_pointer = &actual;
  [invocation setArgument:&actual_pointer atIndex:3];
  [invocation invokeWithTarget:client];

  NSRect answer = NSZeroRect;
  [invocation getReturnValue:&answer];
  *rect = answer;
  if (actual_range != nullptr) {
    *actual_range = actual;
  }
  return true;
}

}  // namespace mac
}  // namespace mozc
