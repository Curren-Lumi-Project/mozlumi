// Copyright 2026
// Licensed under the same terms as Mozc.

#ifndef MOZC_MAC_CLIENT_RECT_QUERY_H_
#define MOZC_MAC_CLIENT_RECT_QUERY_H_

#import <Foundation/Foundation.h>

#include <string>

namespace mozc {
namespace mac {

// Mozlumi (1.3.4 Build 71): asks |client| (an IMKTextInput client) for
// firstRectForCharacterRange:actualRange: through NSInvocation, which receives
// the rectangle into a buffer.  In Build 70 the rectangle returned by the
// direct call was not a position in any application (Codex, Claude and
// Antigravity), while answers received into a buffer
// (attributesForCharacterIndex:lineHeightRectangle:) and answers made of
// integers (markedRange) were.
//
// Returns false without asking if |client| does not have the method or its
// method signature is not the expected one.  |return_type| (if not null) is
// the return type in the method signature, for the candidate position log.
// The caller catches exceptions.
bool AskFirstRectForCharacterRange(id client, NSRange range, NSRect *rect,
                                   NSRange *actual_range,
                                   std::string *return_type);

}  // namespace mac
}  // namespace mozc

#endif  // MOZC_MAC_CLIENT_RECT_QUERY_H_
