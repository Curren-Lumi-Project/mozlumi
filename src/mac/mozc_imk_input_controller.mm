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

#import "mac/mozc_imk_input_controller.h"

#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <InputMethodKit/IMKInputController.h>
#import <InputMethodKit/IMKServer.h>
#import <objc/runtime.h>

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <utility>

#import "mac/KeyCodeMap.h"
#import "mac/renderer_receiver.h"
#include "mac/candidate_rectangle.h"
#include "mac/client_rect_query.h"
#include "mac/debug_log_export.h"
#include "mac/mozlumi_debug_public_key.h"
#include "mac/zenz_context_acquisition.h"

#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/const.h"
#include "base/mac/mac_process.h"
#include "base/mac/mac_util.h"
#include "base/process.h"
#include "base/system_util.h"
#include "base/util.h"
#include "client/client.h"
#include "ipc/ipc.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "renderer/candidate_position_log.h"
#include "renderer/renderer_client.h"

using mozc::kProductNameInEnglish;
using mozc::MacProcess;
using mozc::commands::Capability;
using mozc::commands::CompositionMode;
using mozc::commands::KeyEvent;
using mozc::commands::Output;
using mozc::commands::Preedit;
using mozc::commands::RendererCommand;
using mozc::commands::SessionCommand;
using mozc::config::Config;
// less<> is necessary to compare between std::string and absl::string_view.
using SetOfString = std::set<std::string, std::less<>>;

@interface MozcImkInputController ()
- (void)cancelDelayedSessionCommand;
- (void)delayedInvokeSessionCommandFromTimer:(NSTimer *)timer;
- (void)dispatchSessionCommand:(const SessionCommand *)command client:(id)sender;
- (void)resetWritingDirection;
- (void)updateWritingDirectionFromAttributes:(NSDictionary *)attributes;
- (void)queryRendererRectangles:(RendererCommand *)command
                         reason:(const char *)reason;
- (void)widenRendererRectangle:(RendererCommand *)command
                      position:(int32_t)position
                        reason:(const char *)reason;
- (void)logCharacterAtRendererRectangle:
            (const RendererCommand::Rectangle *)rectangle
                                 client:(id)client
                             baseHeight:(double)baseHeight
                                 reason:(const char *)reason;
- (void)cancelRendererPositionRecheck;
- (void)scheduleRendererPositionRecheck;
- (void)probeRendererPosition:(NSNumber *)delayMs;
- (void)writeCandidatePositionLog:(absl::string_view)message;
@end

namespace {
// Global object used as a singleton used as a proxy to receive messages from
// the renderer process.
RendererReceiver *gRendererReceiver = nil;

// TODO(horo): This value should be get from system configuration.
//  DoubleClickInterval can be get from NSEvent (MacOSX ver >= 10.6)
constexpr NSTimeInterval kDoubleTapInterval = 0.5;

constexpr int kMaxSurroundingLength = 20;
// Legacy generic surrounding-context acquisition keeps the historical client
// length cap because some applications make attributedSubstringFromRange:
// expensive on large documents. Zenz-specific acquisition is independently
// bounded to a small native range and does not inherit this document-size cap.
constexpr int kGenericSurroundingTextClientLengthLimit = 1000;

constexpr absl::string_view kRomanModeId = "com.apple.inputmethod.Roman";
constexpr absl::string_view kKatakanaModeId = "com.apple.inputmethod.Japanese.Katakana";
constexpr absl::string_view kHalfWidthKanaModeId = "com.apple.inputmethod.Japanese.HalfWidthKana";
constexpr absl::string_view kFullWidthRomanModeId = "com.apple.inputmethod.Japanese.FullWidthRoman";
constexpr absl::string_view kHiraganaModeId = "com.apple.inputmethod.Japanese";

CompositionMode GetCompositionMode(absl::string_view mode_id) {
  if (mode_id.empty()) {
    LOG(ERROR) << "mode_id is initialized.";
    return mozc::commands::DIRECT;
  }
  DLOG(INFO) << mode_id;

  // The information for ID names was available at
  // /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/System/Library/Frameworks/
  // Carbon.framework/Versions/A/Frameworks/HIToolbox.framework/Versions/A/Headers/TextServices.h
  // These IDs are also defined in Info.plist.
  if (mode_id == kRomanModeId) {
    return mozc::commands::HALF_ASCII;
  }
  if (mode_id == kKatakanaModeId) {
    return mozc::commands::FULL_KATAKANA;
  }
  if (mode_id == kHalfWidthKanaModeId) {
    return mozc::commands::HALF_KATAKANA;
  }
  if (mode_id == kFullWidthRomanModeId) {
    return mozc::commands::FULL_ASCII;
  }
  if (mode_id == kHiraganaModeId) {
    return mozc::commands::HIRAGANA;
  }

  LOG(ERROR) << "The code should not reach here.";
  return mozc::commands::DIRECT;
}

absl::string_view GetModeId(CompositionMode mode) {
  switch (mode) {
    case mozc::commands::DIRECT:
    case mozc::commands::HALF_ASCII:
      return kRomanModeId;
    case mozc::commands::FULL_KATAKANA:
      return kKatakanaModeId;
    case mozc::commands::HALF_KATAKANA:
      return kHalfWidthKanaModeId;
    case mozc::commands::FULL_ASCII:
      return kFullWidthRomanModeId;
    case mozc::commands::HIRAGANA:
      return kHiraganaModeId;
    default:
      LOG(ERROR) << "The code should not reach here.";
      return kRomanModeId;
  }
}

bool CanOpenLink(absl::string_view bundle_id) {
  // Should not open links during screensaver.
  return bundle_id != "com.apple.securityagent";
}

bool CanSelectedRange(absl::string_view bundle_id) {
  // Do not call selectedRange: method for the following
  // applications because it could lead to application crash.
  const bool is_supported = bundle_id != "com.microsoft.Excel" &&
                            bundle_id != "com.microsoft.Powerpoint" &&
                            bundle_id != "com.microsoft.Word";
  return is_supported;
}

bool CanDisplayModeSwitch(absl::string_view bundle_id) {
  // Do not call selectInputMode: method for the following
  // applications because it could cause some unexpected behavior.
  // MS-Word: When the display mode goes to ASCII but there is no
  // compositions, it goes to direct input mode instead of Half-ASCII
  // mode.  When the first composition character is alphanumeric (such
  // like pressing Shift-A at first), that character is directly
  // inserted into application instead of composition starting "A".
  return bundle_id != "com.microsoft.Word";
}

bool CanSurroundingText(absl::string_view bundle_id) {
  // Disables the surrounding text feature for the following application
  // because calling attributedSubstringFromRange to it is very heavy.
  return bundle_id != "com.evernote.Evernote";
}

bool HasLiveConversionReading(const Output &output) {
  return output.has_preedit() &&
         (output.live_conversion() || output.pre_live_conversion_reading());
}

bool ShouldDisplayRendererForOutput(const Output &output,
                                    bool show_conversion_status_indicator) {
  const bool status_visible = show_conversion_status_indicator &&
      output.has_preedit() && output.preedit().segment_size() > 0;
  return (output.has_candidate_window() &&
          output.candidate_window().candidate_size() > 0) ||
         HasLiveConversionReading(output) || status_visible;
}

bool ShouldSuppressCandidateWindowForLiveConversion(
    const Output &output, bool use_live_conversion) {
  if (!use_live_conversion ||
      !output.has_candidate_window() ||
      output.candidate_window().candidate_size() == 0 ||
      output.live_conversion()) {
    return false;
  }

  const mozc::commands::CandidateWindow &candidate_window =
      output.candidate_window();

  // focused_index is the protocol-level distinction between an actual
  // candidate-selection state and a passive suggestion state.  Do not infer
  // this state from the physical key or require a particular category.
  return !candidate_window.has_focused_index();
}

bool ShouldRecalculateRendererPosition(const RendererCommand &command,
                                       bool show_conversion_status_indicator) {
  return !command.visible() || (command.has_output() &&
      (HasLiveConversionReading(command.output()) ||
       (show_conversion_status_indicator &&
        command.output().has_preedit())));
}

int32_t GetRendererAnchorPosition(const Output &output) {
  // CandidateWindow::position is the protocol-defined position within the
  // composition.  Live conversion must not replace it with cursor - 1,
  // because doing so moves a suggestion toward the end of a multi-character
  // preedit.
  if (output.has_candidate_window()) {
    return output.candidate_window().position();
  }

  // A live-conversion ruby window can be displayed without a candidate
  // window.  Such a window is anchored to the start of the composition.
  return 0;
}

void SetRendererRectangle(
    const NSRect &line_rect, const NSPoint &baseline,
    RendererCommand::Rectangle *rectangle) {
  const int right_offset = line_rect.size.width;
  const int top_offset = -line_rect.size.height;

  rectangle->set_left(baseline.x);
  rectangle->set_right(baseline.x + right_offset);
  rectangle->set_top(baseline.y + top_offset);
  rectangle->set_bottom(baseline.y);
}

// Mozlumi (1.3.4 Build 70): the height of the base screen (the screen at the
// origin of the Cocoa screen coordinates), as the renderer uses it.
double GetBaseScreenHeight() {
  NSRect baseFrame = NSZeroRect;
  for (NSScreen *baseScreen in [NSScreen screens]) {
    baseFrame = [baseScreen frame];
    if (baseFrame.origin.x == 0 && baseFrame.origin.y == 0) {
      break;
    }
  }
  return baseFrame.size.height;
}

// Mozlumi: how long to wait before asking the application again where the
// composition is, after the candidate window is shown or updated
// (see recheckRendererPosition).
constexpr NSTimeInterval kRendererPositionRecheckDelay = 0.2;

// Mozlumi: returns true if |updated| is on another line than |current|.
// Moves along the same line are ignored, so that the window does not move
// back and forth in applications that report the caret instead of the
// requested character.
bool IsRendererRectangleOnAnotherLine(
    const RendererCommand::Rectangle &current,
    const RendererCommand::Rectangle &updated, bool vertical_writing) {
  // The application did not answer.
  if (updated.bottom() <= updated.top() ||
      (updated.left() == 0 && updated.bottom() == 0)) {
    return false;
  }
  if (vertical_writing) {
    const int32_t half_line =
        std::max<int32_t>(1, (updated.right() - updated.left()) / 2);
    return std::abs(updated.left() - current.left()) >= half_line;
  }
  const int32_t half_line =
      std::max<int32_t>(1, (updated.bottom() - updated.top()) / 2);
  return std::abs(updated.top() - current.top()) >= half_line ||
         std::abs(updated.bottom() - current.bottom()) >= half_line;
}

// Mozlumi (diagnostic, Build 63): after the window is shown or updated, the
// application is asked again at these times (milliseconds) only to write its
// answer to the candidate position log.  The window is not moved by these.
constexpr int kRendererPositionProbeDelaysMs[] = {600, 1500};

// Mozlumi (diagnostic): "(left,top,right,bottom)" for the candidate position
// log.
std::string FormatRendererRectangle(const RendererCommand::Rectangle &rectangle) {
  return absl::StrCat("(", rectangle.left(), ",", rectangle.top(), ",",
                      rectangle.right(), ",", rectangle.bottom(), ")");
}

// Mozlumi (diagnostic): the number of characters of the composition, for the
// candidate position log.  The text itself is not written.
uint32_t GetPreeditCharCount(const Output &output) {
  if (!output.has_preedit()) {
    return 0;
  }
  uint32_t count = 0;
  for (const Preedit::Segment &segment : output.preedit().segment()) {
    count += segment.value_length();
  }
  return count;
}

// Mozlumi (1.3.4): shows |message| in a dialog.  The input method has no
// window of its own, so osascript shows it, as the updater does.  The message
// is passed as an argument, not as a part of the script.
void ShowMozlumiMessage(NSString *message) {
  NSTask *task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/osascript"];
  task.arguments = @[
    @"-e", @"on run argv",
    @"-e",
    @"display dialog (item 1 of argv) with title \"Mozlumi\" "
    @"buttons {\"OK\"} default button \"OK\"",
    @"-e", @"end run", message
  ];
  NSError *error = nil;
  if (![task launchAndReturnError:&error]) {
    LOG(ERROR) << "Failed to show a message: "
               << error.localizedDescription.UTF8String;
  }
}

// Mozlumi (1.3.4): shows |message| with |buttons| (the last one is the
// default) and calls |handler| on the main queue with the number of the
// pressed button (1 for the first one), or 0 when the dialog could not be
// shown.  osascript runs in its own process, so the input method is not
// blocked while the dialog is open.  The button is returned as a number: text
// returned by osascript started from the input method can come back in
// another encoding (Build 65: 「メールで送る」 did not match).
void AskMozlumiQuestion(NSString *message, NSArray<NSString *> *buttons,
                        void (^handler)(NSInteger button)) {
  NSTask *task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/osascript"];
  // argv: item 1 is the message, the rest are the buttons.
  NSMutableArray<NSString *> *arguments = [NSMutableArray arrayWithArray:@[
    @"-e", @"on run argv",
    @"-e", @"set theButtons to items 2 thru -1 of argv",
    @"-e",
    @"set theResult to display dialog (item 1 of argv) with title \"Mozlumi\" "
    @"buttons theButtons default button (count of theButtons)",
    @"-e", @"set thePressed to button returned of theResult",
    @"-e", @"repeat with i from 1 to count of theButtons",
    @"-e", @"if item i of theButtons is thePressed then return i",
    @"-e", @"end repeat",
    @"-e", @"return 0",
    @"-e", @"end run", message
  ]];
  [arguments addObjectsFromArray:buttons];
  task.arguments = arguments;
  NSPipe *pipe = [NSPipe pipe];
  task.standardOutput = pipe;
  task.standardError = [NSFileHandle fileHandleWithNullDevice];
  task.terminationHandler = ^(NSTask *finished) {
    NSData *data = [[pipe fileHandleForReading] readDataToEndOfFile];
    NSInteger button = 0;
    if (finished.terminationStatus == 0) {
      NSString *output = [[NSString alloc] initWithData:data
                                               encoding:NSASCIIStringEncoding];
      button = [output integerValue];
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      handler(button);
    });
  };
  NSError *error = nil;
  if (![task launchAndReturnError:&error]) {
    LOG(ERROR) << "Failed to show a question: "
               << error.localizedDescription.UTF8String;
    handler(0);
  }
}

// Mozlumi (1.3.4): the address for the exported debug logs.  It is written
// only here (in the mail that the user's mail app opens, and in the message
// shown when no mail app opens).
NSString *const kMozlumiDebugLogMailAddress = @"mozlumi@curren-lumi.blog";
NSString *const kMozlumiDebugLogMailSubject = @"Mozlumi の不具合の記録";

// Kept while the mail app opens the message.
NSSharingService *gDebugLogMailService = nil;

void ShowDebugLogMailFailure(NSString *name) {
  ShowMozlumiMessage([NSString
      stringWithFormat:@"メールアプリを開けませんでした。\n\n"
                       @"デスクトップに保存した「%@」を、%@ 宛ての"
                       @"メールに添付して送ってください。",
                       name, kMozlumiDebugLogMailAddress]);
}

// Mozlumi (1.3.4): opens a new mail to the developer in the user's mail app.
// The mail app sends it when the user chooses to; Mozlumi itself never
// accesses the network.
//  - The Mac's Mail is the default mail app: the sharing service of Mail
//    attaches the exported file.
//  - Other mail apps: a mailto: link (address, subject and body).  A mailto:
//    link cannot attach a file, so the body asks the user to attach the file
//    shown in Finder.
void ComposeDebugLogMail(NSURL *url, NSString *name) {
  NSWorkspace *workspace = [NSWorkspace sharedWorkspace];
  NSURL *mail_app =
      [workspace URLForApplicationToOpenURL:[NSURL URLWithString:@"mailto:"]];
  NSString *mail_app_id =
      mail_app != nil ? [[NSBundle bundleWithURL:mail_app] bundleIdentifier]
                      : nil;
  // Mozlumi (debug mode): which mail app opens the mail.
  mozc::renderer::WriteCandidatePositionLog(absl::StrCat(
      "imk debug-log mail app=",
      mail_app_id != nil ? mail_app_id.UTF8String : "none"));

  if ([mail_app_id isEqualToString:@"com.apple.mail"]) {
    NSArray *items = @[
      @"Mozlumi の不具合の記録を送ります。\n\n"
      @"どんなときに起きたか（アプリ・時刻・何をしていたか）：\n\n",
      url
    ];
    NSSharingService *service = [NSSharingService
        sharingServiceNamed:NSSharingServiceNameComposeEmail];
    if (service != nil && [service canPerformWithItems:items]) {
      service.recipients = @[ kMozlumiDebugLogMailAddress ];
      service.subject = kMozlumiDebugLogMailSubject;
      gDebugLogMailService = service;
      [service performWithItems:items];
      mozc::renderer::WriteCandidatePositionLog(
          "imk debug-log mail via=sharing");
      return;
    }
  }

  if (mail_app == nil) {
    ShowDebugLogMailFailure(name);
    return;
  }
  NSString *body = [NSString
      stringWithFormat:@"Mozlumi の不具合の記録を送ります。\r\n\r\n"
                       @"（デスクトップに保存した「%@」を、このメールに"
                       @"添付してください。Finder に表示しています）\r\n\r\n"
                       @"どんなときに起きたか（アプリ・時刻・何をしていたか）："
                       @"\r\n\r\n",
                       name];
  NSURLComponents *components = [[NSURLComponents alloc] init];
  components.scheme = @"mailto";
  components.path = kMozlumiDebugLogMailAddress;
  components.queryItems = @[
    [NSURLQueryItem queryItemWithName:@"subject"
                                value:kMozlumiDebugLogMailSubject],
    [NSURLQueryItem queryItemWithName:@"body" value:body],
  ];
  NSURL *link = components.URL;
  if (link == nil || ![workspace openURL:link]) {
    mozc::renderer::WriteCandidatePositionLog("imk debug-log mail via=none");
    ShowDebugLogMailFailure(name);
    return;
  }
  mozc::renderer::WriteCandidatePositionLog("imk debug-log mail via=mailto");
}

NSUInteger CodePointOffsetToUtf16Offset(NSString *text, uint32_t code_point_offset) {
  const NSUInteger length = [text length];
  NSUInteger utf16_offset = 0;
  uint32_t current_code_point = 0;
  while (utf16_offset < length && current_code_point < code_point_offset) {
    const unichar first = [text characterAtIndex:utf16_offset];
    ++utf16_offset;
    if (first >= 0xD800 && first <= 0xDBFF && utf16_offset < length) {
      const unichar second = [text characterAtIndex:utf16_offset];
      if (second >= 0xDC00 && second <= 0xDFFF) {
        ++utf16_offset;
      }
    }
    ++current_code_point;
  }
  return utf16_offset;
}
bool IsHighSurrogate(unichar value) {
  return value >= 0xD800 && value <= 0xDBFF;
}

bool IsLowSurrogate(unichar value) {
  return value >= 0xDC00 && value <= 0xDFFF;
}

NSString *TrimIncompleteZenzSurrogateEdges(NSString *text) {
  if (text == nil) {
    return nil;
  }

  NSUInteger begin = 0;
  NSUInteger end = [text length];

  if (begin < end && IsLowSurrogate([text characterAtIndex:begin])) {
    ++begin;
  }
  if (begin < end && IsHighSurrogate([text characterAtIndex:end - 1])) {
    --end;
  }

  if (begin == 0 && end == [text length]) {
    return text;
  }
  return [text substringWithRange:NSMakeRange(begin, end - begin)];
}

}  // namespace

@implementation MozcImkInputController
#pragma mark accessors for testing
@synthesize keyCodeMap = keyCodeMap_;
@synthesize yenSignCharacter = yenSignCharacter_;
@synthesize mode = mode_;
@synthesize rendererCommand = rendererCommand_;
@synthesize replacementRange = replacementRange_;
@synthesize imkClientForTest = imkClientForTest_;
@synthesize useLiveConversionForTest = useLiveConversion_;
@synthesize useZenzContextAcquisitionForTest = useZenzContextAcquisition_;
@synthesize secureEventInputStateForTest = secureEventInputStateForTest_;
- (mozc::client::ClientInterface *)mozcClient {
  return mozcClient_.get();
}
- (void)setMozcClient:(std::unique_ptr<mozc::client::ClientInterface>)newMozcClient {
  mozcClient_ = std::move(newMozcClient);
}
- (mozc::renderer::RendererInterface *)renderer {
  return mozcRenderer_.get();
}
- (void)setRenderer:(std::unique_ptr<mozc::renderer::RendererInterface>)newRenderer {
  mozcRenderer_ = std::move(newRenderer);
}

#pragma mark object init/dealloc
// Initializer designated in IMKInputController. see:
// https://developer.apple.com/documentation/inputmethodkit/imkinputcontroller?language=objc

- (id)initWithServer:(IMKServer *)server delegate:(id)delegate client:(id)inputClient {
  // If server is nil, we are in the unit test environment.
  if (server == nil) {
    self = [super init];
    imkClientForTest_ = inputClient;
  } else {
    self = [super initWithServer:server delegate:delegate client:inputClient];
    imkClientForTest_ = nil;
  }
  if (!self) {
    return self;
  }
  keyCodeMap_ = [[KeyCodeMap alloc] init];
  replacementRange_ = NSMakeRange(NSNotFound, 0);
  originalString_ = [[NSMutableString alloc] init];
  composedString_ = [[NSMutableAttributedString alloc] init];
  cursorPosition_ = -1;
  useUnspecifiedSelectionRange_ = false;
  mode_ = mozc::commands::DIRECT;
  suppressSuggestion_ = false;
  yenSignCharacter_ = mozc::config::Config::YEN_SIGN;
  hasWritingDirection_ = false;
  verticalWriting_ = false;
  liveConversionAnchorLeft_ = 0;
  hasLiveConversionAnchorLeft_ = false;
  useLiveConversion_ = false;
  useConversionStatusIndicator_ = false;
  useZenzContextAcquisition_ = false;
  secureEventInputStateForTest_ = (server == nil) ? 0 : -1;
  // Unit tests inject mock renderer/client objects immediately after
  // construction. Avoid creating production process/IPC dependencies in the
  // server == nil test environment.
  if (server != nil) {
    mozcRenderer_ = mozc::renderer::RendererClient::Create();
    mozcClient_ = mozc::client::ClientFactory::NewClient();
  }
  lastKeyDownTime_ = 0;
  lastKeyCode_ = 0;

  // We don't check the return value of NSBundle because it fails during tests.
  [[NSBundle mainBundle] loadNibNamed:@"Config" owner:self topLevelObjects:nil];
  const bool hasRuntimeDependencies =
      server == nil || (mozcRenderer_ != nullptr && mozcClient_ != nullptr);
  if (!originalString_ || !composedString_ || !hasRuntimeDependencies) {
    self = nil;
  } else {
    DLOG(INFO) << [[NSString
        stringWithFormat:@"initWithServer: %@ %@ %@", server, delegate, inputClient] UTF8String];
    if (mozcRenderer_ && !mozcRenderer_->Activate()) {
      LOG(ERROR) << "Cannot activate renderer";
      mozcRenderer_.reset();
    }
    [self setupClientBundle:inputClient];
    if (mozcClient_) {
      [self setupCapability];
    }
    RendererCommand::ApplicationInfo *applicationInfo = rendererCommand_.mutable_application_info();
    applicationInfo->set_process_id(::getpid());
    // thread_id and receiver_handle are not used currently in Mac but
    // set some values to prevent warning.
    applicationInfo->set_thread_id(0);
    applicationInfo->set_receiver_handle(0);
  }

  return self;
}

- (void)dealloc {
  [self cancelDelayedSessionCommand];
  keyCodeMap_ = nil;
  originalString_ = nil;
  composedString_ = nil;
  imkClientForTest_ = nil;
  mozcRenderer_.reset();
  mozcClient_.reset();
  DLOG(INFO) << "dealloc server";
}

- (id)client {
  if (imkClientForTest_) {
    return imkClientForTest_;
  }
  return [super client];
}

- (NSMenu *)menu {
  return menu_;
}

#pragma mark IMKStateSetting Protocol
// Currently it just ignores the following methods:
//   Modes, showPreferences, valueForTag
// They are described at
// https://developer.apple.com/documentation/inputmethodkit/imkstatesetting?language=objc

- (void)activateServer:(id)sender {
  if (imkClientForTest_) {
    return;
  }
  [super activateServer:sender];
  [self setupClientBundle:sender];
  // Mozlumi: tell the session which application this input belongs to, so
  // that the text committed here is kept by application as the AI context
  // (and is used again when the user comes back to this application).
  if (mozcClient_ && !clientBundle_.empty()) {
    SessionCommand appCommand;
    appCommand.set_type(SessionCommand::SET_ZENZ_CONTEXT_APP);
    appCommand.set_text(clientBundle_);
    Output appOutput;
    mozcClient_->SendCommand(appCommand, &appOutput);
  }
  if (rendererCommand_.visible() && mozcRenderer_) {
    mozcRenderer_->ExecCommand(rendererCommand_);
  }
  [self handleConfig];

  // Sets this controller as the active controller to receive messages from the renderer process.
  [gRendererReceiver setCurrentController:self];

  std::string window_name, window_owner;
  if (mozc::MacUtil::GetFrontmostWindowNameAndOwner(&window_name, &window_owner)) {
    DLOG(INFO) << "frontmost window name: \"" << window_name << "\" " << "owner: \"" << window_owner
               << "\"";
    suppressSuggestion_ = mozc::MacUtil::IsSuppressSuggestionWindow(window_name, window_owner);
  }

  DLOG(INFO) << kProductNameInEnglish << " client (" << self << "): activated for " << sender;
  DLOG(INFO) << "sender bundleID: " << clientBundle_;
}

- (void)deactivateServer:(id)sender {
  // Mozlumi: the candidate window is hidden below. Do not let a pending
  // position check show it again.
  [self cancelRendererPositionRecheck];
  if (imkClientForTest_) {
    return;
  }

  [self cancelDelayedSessionCommand];

  // Mozlumi: when the focus moves to another window or text field, the text
  // committed here is no longer the text before the cursor. Tell the session
  // to forget it, so that the AI does not convert with the wrong context.
  if (mozcClient_) {
    SessionCommand forgetCommand;
    forgetCommand.set_type(SessionCommand::FORGET_RECENT_COMMIT_CONTEXT);
    Output forgetOutput;
    mozcClient_->SendCommand(forgetCommand, &forgetOutput);
  }

  RendererCommand clearCommand;
  clearCommand.set_type(RendererCommand::UPDATE);
  clearCommand.set_visible(false);
  clearCommand.clear_output();
  if (mozcRenderer_) {
    mozcRenderer_->ExecCommand(clearCommand);
  }
  DLOG(INFO) << kProductNameInEnglish << " client (" << self << "): deactivated";
  DLOG(INFO) << "sender bundleID: " << clientBundle_;
  [super deactivateServer:sender];
}

- (NSUInteger)recognizedEvents:(id)sender {
  // Because we want to handle single Shift key pressing later, now I
  // turned on NSFlagsChanged also.
  return NSEventMaskKeyDown | NSEventMaskFlagsChanged;
}

// This method is called when a user changes the input mode.
- (void)setValue:(id)value forTag:(long)tag client:(id)sender {
  if (imkClientForTest_) {
    return;
  }

  CompositionMode new_mode = [value isKindOfClass:[NSString class]]
                                 ? GetCompositionMode([value UTF8String])
                                 : mozc::commands::DIRECT;
  if (new_mode == mozc::commands::HALF_ASCII && [composedString_ length] == 0) {
    new_mode = mozc::commands::DIRECT;
  }

  [self switchMode:new_mode client:sender];
  [self handleConfig];
  [super setValue:value forTag:tag client:sender];
}

#pragma mark internal methods

- (void)handleConfig {
  // Get the config and set client-side behaviors
  Config config;
  if (!mozcClient_->GetConfig(&config)) {
    LOG(ERROR) << "Cannot obtain the current config";
    return;
  }

  InputMode input_mode = ASCII;
  if (config.preedit_method() == Config::KANA) {
    input_mode = KANA;
  }
  [keyCodeMap_ setInputMode:input_mode];
  yenSignCharacter_ = config.yen_sign_character();
  useLiveConversion_ = config.use_live_conversion();
  useConversionStatusIndicator_ = config.show_conversion_status_indicator();
  // Avoid an extra TEST_SEND_KEY round trip for ordinary Mozc input.
  // Mozlumi: AI conversion (Option+Tab) also uses the surrounding text. The
  // preflight runs only when a new composition starts.
  useZenzContextAcquisition_ =
      (useLiveConversion_ && config.use_zenz_live_correction()) ||
      config.use_ai_conversion();
  // Mozlumi (1.3.4): the candidate position log is written only in the debug
  // mode.  The renderer is told in the renderer command.
  mozc::renderer::SetCandidatePositionLogEnabled(config.mozlumi_debug_log());
  rendererCommand_.set_mozlumi_debug_log(config.mozlumi_debug_log());

  if (config.use_japanese_layout()) {
    // Apple does not have "Japanese" layout actually -- here sets
    // "US" layout, which means US-ASCII layout or JIS layout
    // depending on which type of keyboard is actually connected.
    [[self client] overrideKeyboardWithKeyboardNamed:@"com.apple.keylayout.US"];
  }
}

- (void)setupClientBundle:(id)sender {
  NSString *bundleIdentifier = [sender bundleIdentifier];
  if (bundleIdentifier != nil && [bundleIdentifier length] > 0) {
    clientBundle_.assign([bundleIdentifier UTF8String]);
  }
}

- (void)setupCapability {
  Capability capability;

  if (CanSelectedRange(clientBundle_)) {
    capability.set_text_deletion(Capability::DELETE_PRECEDING_TEXT);
  } else {
    capability.set_text_deletion(Capability::NO_TEXT_DELETION_CAPABILITY);
  }

  mozcClient_->set_client_capability(capability);
}

// Mode changes to direct and clean up the status.
- (void)switchModeToDirect:(id)sender {
  mode_ = mozc::commands::DIRECT;
  DLOG(INFO) << "Mode switch: HIRAGANA, KATAKANA, etc. -> DIRECT";
  KeyEvent keyEvent;
  Output output;
  keyEvent.set_special_key(mozc::commands::KeyEvent::OFF);
  mozcClient_->SendKey(keyEvent, &output);
  if (output.has_result()) {
    [self commitText:output.result().value().c_str() client:sender];
  }
  if ([composedString_ length] > 0) {
    [self updateComposedString:nullptr];
    [self clearCandidates];
  }
}

- (void)switchMode:(CompositionMode)new_mode client:(id)sender {
  if (mode_ == new_mode) {
    return;
  }

  if (new_mode == mozc::commands::DIRECT) {
    // Turn off the IME and commit the composing text.
    DLOG(INFO) << "Mode switch: HIRAGANA, KATAKANA, etc. -> DIRECT";
    KeyEvent keyEvent;
    Output output;
    keyEvent.set_special_key(mozc::commands::KeyEvent::OFF);
    mozcClient_->SendKey(keyEvent, &output);
    if (output.has_result()) {
      [self commitText:output.result().value().c_str() client:sender];
    }
    if ([composedString_ length] > 0) {
      [self updateComposedString:nullptr];
      [self clearCandidates];
    }
    mode_ = mozc::commands::DIRECT;
    return;
  }

  if (mode_ == mozc::commands::DIRECT) {
    // Turn on the IME as the mode is changed from DIRECT to an active mode.
    DLOG(INFO) << "Mode switch: DIRECT -> HIRAGANA, KATAKANA, etc.";
    KeyEvent keyEvent;
    Output output;
    keyEvent.set_special_key(mozc::commands::KeyEvent::ON);
    mozcClient_->SendKey(keyEvent, &output);
  }

  // Switch composition mode.
  DLOG(INFO) << "Switch composition mode.";
  SessionCommand command;
  command.set_type(mozc::commands::SessionCommand::SWITCH_COMPOSITION_MODE);
  command.set_composition_mode(new_mode);
  Output output;
  mozcClient_->SendCommand(command, &output);
  mode_ = new_mode;
}

- (void)switchDisplayMode {
  if (!CanDisplayModeSwitch(clientBundle_)) {
    return;
  }

  absl::string_view mode_id = GetModeId(mode_);
  [[self client] selectInputMode:[NSString stringWithUTF8String:mode_id.data()]];
}

- (void)commitText:(const char *)text client:(id)sender {
  if (text == nullptr) {
    return;
  }

  [sender insertText:[NSString stringWithUTF8String:text] replacementRange:replacementRange_];
  replacementRange_ = NSMakeRange(NSNotFound, 0);
}

- (void)launchWordRegisterTool:(id)client {
  ::setenv(mozc::kWordRegisterEnvironmentName, "", 1);
  if (CanSelectedRange(clientBundle_)) {
    NSRange selectedRange = [client selectedRange];
    if (selectedRange.location != NSNotFound && selectedRange.length != NSNotFound &&
        selectedRange.length > 0) {
      NSString *text = [[client attributedSubstringFromRange:selectedRange] string];
      if (text != nil) {
        ::setenv(mozc::kWordRegisterEnvironmentName, [text UTF8String], 1);
      }
    }
  }
  MacProcess::LaunchMozcTool("word_register_dialog");
}

- (void)invokeReconvert:(const SessionCommand *)command client:(id)sender {
  if (!CanSelectedRange(clientBundle_)) {
    return;
  }

  NSRange selectedRange = [sender selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound) {
    // the application does not support reconversion.
    return;
  }

  DLOG(INFO) << selectedRange.location << ", " << selectedRange.length;
  SessionCommand sending_command;
  Output output;
  sending_command = *command;

  if (selectedRange.length == 0) {
    // Currently no range is selected for reconversion.  Tries to
    // invoke UNDO instead.
    [self invokeUndo:sender];
    return;
  }

  if (!sending_command.has_text()) {
    NSString *text = [[sender attributedSubstringFromRange:selectedRange] string];
    if (!text) {
      return;
    }
    sending_command.set_text([text UTF8String]);
  }

  if (mozcClient_->SendCommand(sending_command, &output)) {
    replacementRange_ = selectedRange;
    [self processOutput:&output client:sender];
  }
}

- (void)invokeUndo:(id)sender {
  if (!CanSelectedRange(clientBundle_)) {
    return;
  }

  NSRange selectedRange = [sender selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound ||
      // Some applications such like iTunes does not return NSNotFound
      // range but (0, 0).  However, the range starting with negative
      // location has to be invalid, then we can reject such apps.
      selectedRange.location == 0) {
    return;
  }

  DLOG(INFO) << selectedRange.location << ", " << selectedRange.length;
  SessionCommand command;
  Output output;
  command.set_type(SessionCommand::UNDO);
  if (mozcClient_->SendCommand(command, &output)) {
    [self processOutput:&output client:sender];
  }
}

- (void)processOutput:(const mozc::commands::Output *)output client:(id)sender {
  if (output == nullptr) {
    return;
  }
  if (!output->consumed()) {
    return;
  }

  DLOG(INFO) << output->Utf8DebugString();
  if (output->has_url()) {
    NSString *url = [NSString stringWithUTF8String:output->url().c_str()];
    [self openLink:[NSURL URLWithString:url]];
  }

  if (output->has_result()) {
    [self commitText:output->result().value().c_str() client:sender];
  }

  // Handles deletion range.  We do not even handle it for some
  // applications to prevent application crashes.
  if (output->has_deletion_range() && CanSelectedRange(clientBundle_)) {
    if ([composedString_ length] == 0 && replacementRange_.location == NSNotFound) {
      NSRange selectedRange = [sender selectedRange];
      const mozc::commands::DeletionRange &deletion_range = output->deletion_range();
      if (selectedRange.location != NSNotFound || selectedRange.length != NSNotFound ||
          selectedRange.location + deletion_range.offset() > 0) {
        // The offset is a negative value.  See protocol/commands.proto for
        // the details.
        selectedRange.location += deletion_range.offset();
        selectedRange.length += deletion_range.length();
        replacementRange_ = selectedRange;
      }
    } else {
      // We have to consider the case that there is already
      // composition and/or we already set the position of the
      // composition by replacementRange_.  We do nothing here at this
      // time because we already found that it will involve several
      // buggy behaviors with Carbon apps and MS Office.
      // TODO(mukai): find the right behavior.
    }
  }

  [self updateComposedString:&(output->preedit())
                liveConversion:output->live_conversion()];
  [self updateCandidates:output];

  if (output->has_mode()) {
    CompositionMode new_mode = output->mode();
    // Do not allow HALF_ASCII with empty composition.  This should be
    // handled in the converter, but just in case.
    if (new_mode == mozc::commands::HALF_ASCII &&
        (!output->has_preedit() || output->preedit().segment_size() == 0)) {
      new_mode = mozc::commands::DIRECT;
      [self switchMode:new_mode client:sender];
    }
    if (new_mode != mode_) {
      mode_ = new_mode;
      [self switchDisplayMode];
    }
  }

  if (output->has_launch_tool_mode()) {
    switch (output->launch_tool_mode()) {
      case mozc::commands::Output::CONFIG_DIALOG:
        MacProcess::LaunchMozcTool("config_dialog");
        break;
      case mozc::commands::Output::DICTIONARY_TOOL:
        MacProcess::LaunchMozcTool("dictionary_tool");
        break;
      case mozc::commands::Output::WORD_REGISTER_DIALOG:
        [self launchWordRegisterTool:sender];
        break;
      default:
        // do nothing
        break;
    }
  }

  // Handle callbacks.
  if (output->has_callback() && output->callback().has_session_command()) {
    const Output::Callback &callback = output->callback();
    const SessionCommand &callback_command = callback.session_command();
    if (callback.has_delay_millisec() && callback.delay_millisec() > 0) {
      [self cancelDelayedSessionCommand];
      delayedSessionCommand_ = std::make_unique<SessionCommand>(callback_command);
      delayedSessionCommandClient_ = sender;
      const NSTimeInterval delay =
          static_cast<NSTimeInterval>(callback.delay_millisec()) / 1000.0;
      delayedSessionCommandTimer_ =
          [NSTimer scheduledTimerWithTimeInterval:delay
                                           target:self
                                         selector:@selector(delayedInvokeSessionCommandFromTimer:)
                                         userInfo:nil
                                          repeats:NO];
    } else {
      [self dispatchSessionCommand:&callback_command client:sender];
    }
  }
}

- (void)cancelDelayedSessionCommand {
  [delayedSessionCommandTimer_ invalidate];
  delayedSessionCommandTimer_ = nil;
  delayedSessionCommand_.reset();
  delayedSessionCommandClient_ = nil;
}

- (void)delayedInvokeSessionCommandFromTimer:(NSTimer *)timer {
  if (timer != delayedSessionCommandTimer_) {
    return;
  }
  if (!delayedSessionCommand_) {
    return;
  }

  SessionCommand command = *delayedSessionCommand_;
  id sender = delayedSessionCommandClient_;
  [self cancelDelayedSessionCommand];
  [self dispatchSessionCommand:&command client:sender];
}

- (void)dispatchSessionCommand:(const SessionCommand *)command client:(id)sender {
  if (command->type() == SessionCommand::CONVERT_REVERSE) {
    [self invokeReconvert:command client:sender];
  } else if (command->type() == SessionCommand::UNDO) {
    [self invokeUndo:sender];
  } else {
    Output output_for_callback;
    if (mozcClient_->SendCommand(*command, &output_for_callback)) {
      [self processOutput:&output_for_callback client:sender];
    }
  }
}

#pragma mark Mozc Server methods

#pragma mark IMKServerInput Protocol
// Currently MozcImkInputController uses handleEvent:client:
// method to handle key events.  It does not support inputText:client:
// nor inputText:key:modifiers:client:.
// Because MozcImkInputController does not use IMKCandidates,
// the following methods are not needed to implement:
//   candidates
//
// The meaning of these methods are described at:
// https://developer.apple.com/documentation/inputmethodkit/imkserverinput?language=objc

- (id)originalString:(id)sender {
  return originalString_;
}

- (void)updateComposedString:(const Preedit *)preedit {
  [self updateComposedString:preedit liveConversion:false];
}

- (void)updateComposedString:(const Preedit *)preedit
              liveConversion:(bool)live_conversion {
  // If the last and the current composed string length is 0,
  // we don't update the composition.
  if (([composedString_ length] == 0) &&
      ((preedit == nullptr || preedit->segment_size() == 0))) {
    // No composition owns the cached writing direction at this point.  Clear
    // it even though there is no marked-text update to send to the client.
    [self resetWritingDirection];
    return;
  }

  [composedString_ deleteCharactersInRange:NSMakeRange(0, [composedString_ length])];
  cursorPosition_ = -1;
  useUnspecifiedSelectionRange_ = false;
  if (preedit != nullptr) {
    NSDictionary *highlightAttributes =
        [self markForStyle:kTSMHiliteSelectedConvertedText
                   atRange:NSMakeRange(NSNotFound, 0)];
    NSDictionary *underlineAttributes =
        [self markForStyle:kTSMHiliteConvertedText
                   atRange:NSMakeRange(NSNotFound, 0)];

    for (size_t i = 0; i < preedit->segment_size(); ++i) {
      const Preedit::Segment &seg = preedit->segment(static_cast<int32_t>(i));
      NSDictionary *attributes = nil;
      if (!live_conversion) {
        attributes = (seg.annotation() == Preedit::Segment::HIGHLIGHT)
                         ? highlightAttributes
                         : underlineAttributes;
      }
      NSString *seg_string = [NSString stringWithUTF8String:seg.value().c_str()];
      NSAttributedString *seg_attributed_string =
          [[NSAttributedString alloc] initWithString:seg_string attributes:attributes];
      [composedString_ appendAttributedString:seg_attributed_string];
    }

    if (live_conversion && [composedString_ length] > 0) {
      // Live conversion is a conversion preview, not a focused-clause
      // selection.  Leaving the selection unspecified lets AppKit keep its
      // native insertion caret instead of showing Mozc's focused-clause
      // boundary as the caret.
      useUnspecifiedSelectionRange_ = true;
    } else {
      cursorPosition_ = static_cast<int>(
          CodePointOffsetToUtf16Offset([composedString_ string], preedit->cursor()));
    }
  }
  if ([composedString_ length] == 0) {
    [originalString_ setString:@""];
    replacementRange_ = NSMakeRange(NSNotFound, 0);
    [self resetWritingDirection];
  }

  // Update the composed string of the client applications.
  [[self client] setMarkedText:composedString_
                selectionRange:[self selectionRange]
              replacementRange:replacementRange_];
}

- (void)commitComposition:(id)sender {
  if ([composedString_ length] == 0) {
    DLOG(INFO) << "Nothing is committed.";
    return;
  }
  [self commitText:[[composedString_ string] UTF8String] client:sender];

  SessionCommand command;
  Output output;
  command.set_type(SessionCommand::SUBMIT);
  mozcClient_->SendCommand(command, &output);
  [self clearCandidates];
  [self updateComposedString:nullptr];
}

- (id)composedString:(id)sender {
  return composedString_;
}


- (void)clearCandidates {
  [self cancelRendererPositionRecheck];
  if (rendererCommand_.visible()) {
    [self writeCandidatePositionLog:"imk hide"];
  }
  hasLiveConversionAnchorLeft_ = false;
  rendererCommand_.set_type(RendererCommand::UPDATE);
  rendererCommand_.set_visible(false);
  rendererCommand_.clear_output();
  if (mozcRenderer_) {
    mozcRenderer_->ExecCommand(rendererCommand_);
  }
}

// |selecrionRange| method is defined at IMKInputController class and
// means the position of cursor actually.
- (NSRange)selectionRange {
  if (useUnspecifiedSelectionRange_) {
    return NSMakeRange(NSNotFound, 0);
  }
  if (imkClientForTest_) {
    return NSMakeRange(cursorPosition_, 0);
  }

  return (cursorPosition_ == -1)
             ? [super selectionRange]  // default behavior defined at super class
             : NSMakeRange(cursorPosition_, 0);
}

- (void)resetWritingDirection {
  hasWritingDirection_ = false;
  verticalWriting_ = false;

  if (rendererCommand_.has_application_info() &&
      rendererCommand_.application_info().has_composition_target()) {
    rendererCommand_.mutable_application_info()
        ->mutable_composition_target()
        ->clear_vertical_writing();
  }
}

- (void)updateWritingDirectionFromAttributes:(NSDictionary *)attributes {
  // IMKTextOrientationName is returned by
  // attributesForCharacterIndex:lineHeightRectangle:.  Its NSNumber value is
  // YES for horizontal layout and NO for vertical layout.
  if (hasWritingDirection_ || attributes == nil) {
    return;
  }

  id orientation = attributes[IMKTextOrientationName];
  if (![orientation isKindOfClass:[NSNumber class]]) {
    return;
  }

  hasWritingDirection_ = true;
  verticalWriting_ = ![orientation boolValue];
  rendererCommand_.mutable_application_info()
      ->mutable_composition_target()
      ->set_vertical_writing(verticalWriting_);
}

// Asks the client application where the composition is drawn, and stores the
// answer in the preedit rectangles of |command|.  If the application throws,
// the rectangles may be left as they were.
- (void)queryRendererRectangles:(RendererCommand *)command
                         reason:(const char *)reason {
  NSRect preeditRect = NSZeroRect;
  const Output &output = command->output();
  const int32_t position = GetRendererAnchorPosition(output);

  // Some applications throw an exception from
  // attributesForCharacterIndex:lineHeightRectangle:.
  DLOG(INFO) << "attributesForCharacterIndex: " << position;
  @try {
    NSDictionary *clientData =
        [[self client] attributesForCharacterIndex:position
                              lineHeightRectangle:&preeditRect];
    [self updateWritingDirectionFromAttributes:clientData];

    // IMKBaseline is the left-bottom coordinate of the requested character.
    const NSPoint baseline = [clientData[@"IMKBaseline"] pointValue];

    int candidate_left = baseline.x;
    if (HasLiveConversionReading(output)) {
      if (!hasLiveConversionAnchorLeft_) {
        liveConversionAnchorLeft_ = baseline.x;
        hasLiveConversionAnchorLeft_ = true;
      }
      candidate_left = liveConversionAnchorLeft_;
    }

    SetRendererRectangle(
        preeditRect, NSMakePoint(candidate_left, baseline.y),
        command->mutable_preedit_rectangle());

    // Mozlumi (diagnostic): what the application answered.
    [self writeCandidatePositionLog:absl::StrCat(
        "imk ask reason=", reason, " app=", clientBundle_,
        " index=", position,
        " preedit_chars=", GetPreeditCharCount(output),
        " line=(", preeditRect.origin.x, ",", preeditRect.origin.y, ",",
        preeditRect.size.width, ",", preeditRect.size.height, ")",
        " baseline=(", baseline.x, ",", baseline.y, ")",
        " rect=", FormatRendererRectangle(command->preedit_rectangle()))];

    command->clear_ruby_preedit_rectangle();

    if (HasLiveConversionReading(output)) {
      if (position == 0) {
        command->mutable_ruby_preedit_rectangle()->CopyFrom(
            command->preedit_rectangle());
      } else {
        // A passive suggestion may be anchored partway through the
        // composition. Ruby represents the reading of the entire preedit and
        // therefore needs the geometry of character index zero.
        NSRect rubyPreeditRect = NSZeroRect;
        NSDictionary *rubyClientData =
            [[self client] attributesForCharacterIndex:0
                                  lineHeightRectangle:&rubyPreeditRect];
        [self updateWritingDirectionFromAttributes:rubyClientData];
        const NSPoint rubyBaseline =
            [rubyClientData[@"IMKBaseline"] pointValue];

        SetRendererRectangle(
            rubyPreeditRect, rubyBaseline,
            command->mutable_ruby_preedit_rectangle());
      }
    }

    [self widenRendererRectangle:command position:position reason:reason];
  } @catch (NSException *exception) {
    LOG(ERROR) << "Exception from [" << clientBundle_ << "] " << [[exception name] UTF8String]
               << "," << [[exception reason] UTF8String];
    [self writeCandidatePositionLog:absl::StrCat(
        "imk ask reason=", reason, " app=", clientBundle_, " failed")];
  }
}

// Mozlumi (1.3.4 Build 70): some applications answer
// attributesForCharacterIndex:lineHeightRectangle: with another line than the
// one where the composition is drawn (for example right after the input field
// grows), and the candidate window then covers the composition.  The
// application is also asked with firstRectForCharacterRange:actualRange:, and
// when that answer is on another line close by, the candidate window avoids
// both lines (see WidenCandidateRectangle).  This is the same for every
// application.  Vertical writing is left as it was.
//
// Build 71: the rectangle is received through NSInvocation
// (AskFirstRectForCharacterRange), because the rectangle returned by the
// direct call in Build 70 was not a position in any application.
- (void)widenRendererRectangle:(RendererCommand *)command
                      position:(int32_t)position
                        reason:(const char *)reason {
  if (verticalWriting_) {
    return;
  }
  id client = [self client];
  const double baseHeight = GetBaseScreenHeight();
  [self logCharacterAtRendererRectangle:&command->preedit_rectangle()
                                 client:client
                             baseHeight:baseHeight
                                 reason:reason];

  if (![client respondsToSelector:@selector(markedRange)] ||
      ![client respondsToSelector:@selector(firstRectForCharacterRange:actualRange:)]) {
    return;
  }
  @try {
    const NSRange marked = [client markedRange];
    if (marked.location == NSNotFound || marked.length == 0) {
      return;
    }
    const NSUInteger offset = std::min<NSUInteger>(
        static_cast<NSUInteger>(std::max<int32_t>(position, 0)),
        marked.length - 1);
    NSRect first = NSZeroRect;
    std::string returnType;
    const bool asked = mozc::mac::AskFirstRectForCharacterRange(
        client, NSMakeRange(marked.location + offset, 1), &first, nullptr,
        &returnType);
    const bool widened =
        asked && mozc::mac::WidenCandidateRectangle(
                     first.origin.x, first.origin.y, first.size.width,
                     first.size.height, baseHeight,
                     command->mutable_preedit_rectangle());

    // Mozlumi (diagnostic): what the application answered to the second
    // question, and how it was asked.
    [self writeCandidatePositionLog:absl::StrCat(
        "imk first reason=", reason, " app=", clientBundle_,
        " client=", class_getName(object_getClass(client)),
        " type=", returnType, " asked=", asked ? 1 : 0,
        " marked=(", marked.location, ",", marked.length, ")",
        " first=(", first.origin.x, ",", first.origin.y, ",",
        first.size.width, ",", first.size.height, ")",
        " widened=", widened ? 1 : 0,
        " rect=", FormatRendererRectangle(command->preedit_rectangle()))];
  } @catch (NSException *exception) {
    LOG(ERROR) << "Exception from [" << clientBundle_ << "] " << [[exception name] UTF8String]
               << "," << [[exception reason] UTF8String];
    [self writeCandidatePositionLog:absl::StrCat(
        "imk first reason=", reason, " app=", clientBundle_, " failed")];
  }
}

// Mozlumi (diagnostic, Build 71): in debug mode only, asks the application
// whether the middle of the line in its first answer is on the composition
// (characterIndexForPoint:tracking:inMarkedRange:), and writes the answer to
// the candidate position log.  The window is not moved by this.  The text
// itself is not written.
- (void)logCharacterAtRendererRectangle:
            (const RendererCommand::Rectangle *)rectangle
                                 client:(id)client
                             baseHeight:(double)baseHeight
                                 reason:(const char *)reason {
  if (imkClientForTest_ || !mozc::renderer::IsCandidatePositionLogEnabled()) {
    return;
  }
  if (rectangle == nullptr || baseHeight <= 0 ||
      rectangle->bottom() <= rectangle->top() ||
      ![client respondsToSelector:@selector(characterIndexForPoint:tracking:inMarkedRange:)]) {
    return;
  }
  // Cocoa screen coordinates (Y grows upward from the bottom of the base
  // screen).
  const NSPoint point =
      NSMakePoint(rectangle->left() + 2,
                  baseHeight - (rectangle->top() + rectangle->bottom()) / 2.0);
  @try {
    BOOL inMarkedRange = NO;
    const NSInteger index = [client characterIndexForPoint:point
                                                  tracking:kIMKNearestBoundaryMode
                                             inMarkedRange:&inMarkedRange];
    [self writeCandidatePositionLog:absl::StrCat(
        "imk point reason=", reason, " app=", clientBundle_,
        " point=(", point.x, ",", point.y, ")",
        " index=", index == NSNotFound ? int64_t{-1} : static_cast<int64_t>(index),
        " in_marked=", inMarkedRange ? 1 : 0)];
  } @catch (NSException *exception) {
    LOG(ERROR) << "Exception from [" << clientBundle_ << "] " << [[exception name] UTF8String]
               << "," << [[exception reason] UTF8String];
    [self writeCandidatePositionLog:absl::StrCat(
        "imk point reason=", reason, " app=", clientBundle_, " failed")];
  }
}

// Mozlumi (diagnostic): writes |message| to the candidate position log.
// Unit tests do not write it.
- (void)writeCandidatePositionLog:(absl::string_view)message {
  if (imkClientForTest_) {
    return;
  }
  mozc::renderer::WriteCandidatePositionLog(message);
}

- (void)cancelRendererPositionRecheck {
  [NSObject cancelPreviousPerformRequestsWithTarget:self
                                           selector:@selector(recheckRendererPosition)
                                             object:nil];
  for (const int delay_ms : kRendererPositionProbeDelaysMs) {
    [NSObject cancelPreviousPerformRequestsWithTarget:self
                                             selector:@selector(probeRendererPosition:)
                                               object:@(delay_ms)];
  }
}

// Mozlumi: some applications (for example chat applications built on
// Chromium) report where the composition was before they finish moving it,
// such as when the text field grows to two lines.  Then the candidate window
// covers the text being typed.  A moment after the window is shown or
// updated, ask the application again, and move the window if the
// composition is now on another line.
- (void)scheduleRendererPositionRecheck {
  [self cancelRendererPositionRecheck];
  [self performSelector:@selector(recheckRendererPosition)
             withObject:nil
             afterDelay:kRendererPositionRecheckDelay];

  // Mozlumi (diagnostic): the questions only for the log are asked in the
  // debug mode (1.3.4).  Unit tests count the questions to the application,
  // so they are not asked there.
  if (imkClientForTest_ || !mozc::renderer::IsCandidatePositionLogEnabled()) {
    return;
  }
  for (const int delay_ms : kRendererPositionProbeDelaysMs) {
    [self performSelector:@selector(probeRendererPosition:)
               withObject:@(delay_ms)
               afterDelay:delay_ms / 1000.0];
  }
}

// Mozlumi (diagnostic): asks the application again only to write its answer
// to the candidate position log.  The window is not moved.
- (void)probeRendererPosition:(NSNumber *)delayMs {
  if (!mozcRenderer_ || !rendererCommand_.visible() ||
      !rendererCommand_.has_output() ||
      !rendererCommand_.has_preedit_rectangle()) {
    return;
  }

  RendererCommand probed = rendererCommand_;
  [self queryRendererRectangles:&probed reason:"probe"];
  [self writeCandidatePositionLog:absl::StrCat(
      "imk probe after_ms=", [delayMs intValue], " another_line=",
      IsRendererRectangleOnAnotherLine(rendererCommand_.preedit_rectangle(),
                                       probed.preedit_rectangle(),
                                       verticalWriting_)
          ? 1
          : 0,
      " shown=", FormatRendererRectangle(rendererCommand_.preedit_rectangle()))];
}

- (void)recheckRendererPosition {
  if (!mozcRenderer_ || !rendererCommand_.visible() ||
      !rendererCommand_.has_output() ||
      !rendererCommand_.has_preedit_rectangle() ||
      !ShouldDisplayRendererForOutput(rendererCommand_.output(),
                                      useConversionStatusIndicator_)) {
    return;
  }

  RendererCommand rechecked = rendererCommand_;
  [self queryRendererRectangles:&rechecked reason:"recheck"];
  if (!IsRendererRectangleOnAnotherLine(rendererCommand_.preedit_rectangle(),
                                        rechecked.preedit_rectangle(),
                                        verticalWriting_)) {
    [self writeCandidatePositionLog:absl::StrCat(
        "imk recheck moved=0 shown=",
        FormatRendererRectangle(rendererCommand_.preedit_rectangle()))];
    return;
  }

  [self writeCandidatePositionLog:absl::StrCat(
      "imk recheck moved=1 from=",
      FormatRendererRectangle(rendererCommand_.preedit_rectangle()),
      " to=", FormatRendererRectangle(rechecked.preedit_rectangle()))];

  DLOG(INFO) << "The composition moved to another line; moving the candidate window.";
  *rendererCommand_.mutable_preedit_rectangle() = rechecked.preedit_rectangle();
  if (rechecked.has_ruby_preedit_rectangle()) {
    *rendererCommand_.mutable_ruby_preedit_rectangle() =
        rechecked.ruby_preedit_rectangle();
  } else {
    rendererCommand_.clear_ruby_preedit_rectangle();
  }
  mozcRenderer_->ExecCommand(rendererCommand_);
}

- (void)delayedUpdateCandidates {
  [self cancelRendererPositionRecheck];
  if (!mozcRenderer_) {
    return;
  }

  if (!rendererCommand_.has_output() ||
      !ShouldDisplayRendererForOutput(rendererCommand_.output(),
                                      useConversionStatusIndicator_)) {
    if (rendererCommand_.visible()) {
      [self writeCandidatePositionLog:"imk hide"];
    }
    hasLiveConversionAnchorLeft_ = false;
    rendererCommand_.set_visible(false);
    mozcRenderer_->ExecCommand(rendererCommand_);
    return;
  }

  if (!HasLiveConversionReading(rendererCommand_.output())) {
    hasLiveConversionAnchorLeft_ = false;
  }

  // The candidate window position is not recalculated if the
  // candidate already appears on the screen.  Therefore, if a user
  // moves client application window by mouse, candidate window won't
  // follow the move of window.  This is done because:
  //  - some applications like Emacs or Google Chrome don't return the
  //    cursor position correctly.  The candidate window moves
  //    frequently with those application, which irritates users.
  //  - Kotoeri does this too.
  // Mozlumi: the window still follows the composition when it moves to
  // another line (see recheckRendererPosition).
  if (!ShouldRecalculateRendererPosition(rendererCommand_,
                                         useConversionStatusIndicator_)) {
    // Call ExecCommand anyway to update other information like candidate words.
    // Mozlumi (diagnostic): the window stays where it is.
    [self writeCandidatePositionLog:absl::StrCat(
        "imk update keep app=", clientBundle_,
        " index=", GetRendererAnchorPosition(rendererCommand_.output()),
        " preedit_chars=", GetPreeditCharCount(rendererCommand_.output()),
        " shown=", FormatRendererRectangle(rendererCommand_.preedit_rectangle()))];
    mozcRenderer_->ExecCommand(rendererCommand_);
    [self scheduleRendererPositionRecheck];
    return;
  }

  const bool wasVisible = rendererCommand_.visible();
  rendererCommand_.set_visible(true);
  [self queryRendererRectangles:&rendererCommand_
                         reason:(wasVisible ? "update" : "show")];
  mozcRenderer_->ExecCommand(rendererCommand_);
  [self scheduleRendererPositionRecheck];
}

- (void)updateCandidates:(const Output *)output {
  if (output == nullptr) {
    [self clearCandidates];
    return;
  }

  const bool suppress_candidate_window =
      ShouldSuppressCandidateWindowForLiveConversion(
          *output, useLiveConversion_);
  if (suppress_candidate_window &&
      !output->pre_live_conversion_reading()) {
    [self clearCandidates];
    return;
  }

  rendererCommand_.set_type(RendererCommand::UPDATE);
  *rendererCommand_.mutable_output() = *output;
  if (suppress_candidate_window) {
    // Keep the pre-live reading output, but preserve the existing behavior of
    // suppressing the unfocused ordinary suggestion while live conversion is
    // enabled.
    rendererCommand_.mutable_output()->clear_candidate_window();
  }

  // Runs delayedUpdateCandidates in the next event loop.
  // This is because some applications like Google Docs with Chrome returns
  // incorrect cursor position if we call attributesForCharacterIndex here.
  [self performSelector:@selector(delayedUpdateCandidates) withObject:nil afterDelay:0];
}

- (void)openLink:(NSURL *)url {
  // Open a link specified by |url|.  Any opening link behavior should
  // call this method because it checks the capability of application.
  // On some application like login window of screensaver, opening
  // link behavior should not happen because it can cause some
  // security issues.
  if (CanOpenLink(clientBundle_)) {
    [[NSWorkspace sharedWorkspace] openURL:url];
  }
}

- (BOOL)fillSurroundingContext:(mozc::commands::Context *)context client:(id<IMKTextInput>)client {
  NSInteger totalLength = [client length];
  if (totalLength == 0 || totalLength == NSNotFound ||
      totalLength > kGenericSurroundingTextClientLengthLimit) {
    return false;
  }
  NSRange selectedRange = [client selectedRange];
  if (selectedRange.location == NSNotFound || selectedRange.length == NSNotFound) {
    return false;
  }
  NSRange precedingRange = NSMakeRange(0, selectedRange.location);
  if (selectedRange.location > kMaxSurroundingLength) {
    precedingRange =
        NSMakeRange(selectedRange.location - kMaxSurroundingLength, kMaxSurroundingLength);
  }
  NSString *precedingString = [[client attributedSubstringFromRange:precedingRange] string];
  if (precedingString) {
    context->set_preceding_text([precedingString UTF8String]);
    DLOG(INFO) << "preceding_text: \"" << context->preceding_text() << "\"";
  }
  return true;
}

- (BOOL)fillZenzSurroundingContext:(mozc::commands::Context *)context
                            client:(id<IMKTextInput>)client
                   precedingLength:(uint32_t)precedingLength
                   followingLength:(uint32_t)followingLength {
  if (context == nullptr || client == nil) {
    return false;
  }
  if (precedingLength == 0 && followingLength == 0) {
    return true;
  }

  const NSUInteger totalLength = [client length];
  if (totalLength == NSNotFound) {
    return false;
  }

  const NSRange selectedRange = [client selectedRange];
  if (selectedRange.location == NSNotFound ||
      selectedRange.length == NSNotFound) {
    return false;
  }

  const std::optional<mozc::mac::ZenzContextNativeRanges> ranges =
      mozc::mac::GetZenzContextNativeRanges(
          static_cast<size_t>(totalLength),
          static_cast<size_t>(selectedRange.location),
          static_cast<size_t>(selectedRange.length), precedingLength,
          followingLength);
  if (!ranges.has_value()) {
    return false;
  }

  bool succeeded = true;

  if (precedingLength > 0 && ranges->preceding.has_value()) {
    if (context->has_preceding_text() &&
        mozc::Util::CharsLen(context->preceding_text()) >= precedingLength) {
      context->set_zenz_preceding_text(
          mozc::mac::TakeTrailingZenzContextCharacters(
              context->preceding_text(), precedingLength));
    } else {
      const mozc::mac::ZenzContextNativeRange range = *ranges->preceding;
      if (range.length == 0) {
        context->set_zenz_preceding_text("");
      } else {
        @try {
          NSString *nativeText =
              [[client attributedSubstringFromRange:NSMakeRange(
                           static_cast<NSUInteger>(range.location),
                           static_cast<NSUInteger>(range.length))]
                  string];
          nativeText = TrimIncompleteZenzSurrogateEdges(nativeText);
          const char *utf8 =
              nativeText == nil ? nullptr : [nativeText UTF8String];
          if (utf8 == nullptr) {
            succeeded = false;
          } else {
            context->set_zenz_preceding_text(
                mozc::mac::TakeTrailingZenzContextCharacters(
                    utf8, precedingLength));
          }
        } @catch (NSException *exception) {
          LOG(ERROR)
              << "Exception while acquiring Zenz preceding context from ["
              << clientBundle_ << "]: " << [[exception reason] UTF8String];
          succeeded = false;
        }
      }
    }
  }

  if (followingLength > 0 && ranges->following.has_value()) {
    const mozc::mac::ZenzContextNativeRange range = *ranges->following;
    if (range.length == 0) {
      context->set_zenz_following_text("");
    } else {
      @try {
        NSString *nativeText =
            [[client attributedSubstringFromRange:NSMakeRange(
                         static_cast<NSUInteger>(range.location),
                         static_cast<NSUInteger>(range.length))]
                string];
        nativeText = TrimIncompleteZenzSurrogateEdges(nativeText);
        const char *utf8 =
            nativeText == nil ? nullptr : [nativeText UTF8String];
        if (utf8 == nullptr) {
          succeeded = false;
        } else {
          context->set_zenz_following_text(
              mozc::mac::TakeLeadingZenzContextCharacters(
                  utf8, followingLength));
        }
      } @catch (NSException *exception) {
        LOG(ERROR)
            << "Exception while acquiring Zenz following context from ["
            << clientBundle_ << "]: " << [[exception reason] UTF8String];
        succeeded = false;
      }
    }
  }

  return succeeded;
}

- (BOOL)isSecureEventInputEnabledForContext {
  if (secureEventInputStateForTest_ >= 0) {
    return secureEventInputStateForTest_ != 0;
  }
  return IsSecureEventInputEnabled();
}

- (BOOL)handleEvent:(NSEvent *)event client:(id)sender {
  if (event == nullptr || [event isEqual:[NSNull null]]) {
    return NO;
  }
  if ([event type] == NSEventTypeCursorUpdate) {
    [[self client] setMarkedText:composedString_
                  selectionRange:[self selectionRange]
                replacementRange:replacementRange_];
    return NO;
  }
  if ([event type] != NSEventTypeKeyDown && [event type] != NSEventTypeFlagsChanged) {
    return NO;
  }

  // Handle KANA key and EISU key.  We explicitly handles this here
  // for mode switch because some text area such like iPhoto person
  // name editor does not call setValue:forTag:client: method.
  // see:
  // http://www.google.com/support/forum/p/ime/thread?tid=3aafb74ff71a1a69&hl=ja&fid=3aafb74ff71a1a690004aa3383bc9f5d
  if ([event type] == NSEventTypeKeyDown) {
    NSTimeInterval currentTime = [[NSDate date] timeIntervalSince1970];
    const NSTimeInterval elapsedTime = currentTime - lastKeyDownTime_;
    const bool isDoubleTap =
        ([event keyCode] == lastKeyCode_) && (elapsedTime < kDoubleTapInterval);
    lastKeyDownTime_ = currentTime;
    lastKeyCode_ = [event keyCode];

    // these calling of switchMode: can be duplicated if the
    // application sends the setValue:forTag:client: and handleEvent:
    // at the same key event, but that's okay because switchMode:
    // method does nothing if the new mode is same as the current
    // mode.
    if ([event keyCode] == kVK_JIS_Kana) {
      [self switchMode:mozc::commands::HIRAGANA client:sender];
      [self switchDisplayMode];
      if (isDoubleTap) {
        SessionCommand command;
        command.set_type(SessionCommand::CONVERT_REVERSE);
        [self invokeReconvert:&command client:sender];
      }
    } else if ([event keyCode] == kVK_JIS_Eisu) {
      if (isDoubleTap) {
        SessionCommand command;
        command.set_type(SessionCommand::COMMIT_RAW_TEXT);
        [self sendCommand:command];
      }
      CompositionMode new_mode =
          ([composedString_ length] == 0) ? mozc::commands::DIRECT : mozc::commands::HALF_ASCII;
      [self switchMode:new_mode client:sender];
      [self switchDisplayMode];
    }
  }

  if ([keyCodeMap_ isModeSwitchingKey:event]) {
    // Special hack for Eisu/Kana keys.  Sometimes those key events
    // come to this method but we should ignore them because some
    // applications like PhotoShop is stuck.
    return YES;
  }

  // Get the Mozc key event
  KeyEvent keyEvent;
  if (![keyCodeMap_ getMozcKeyCodeFromKeyEvent:event toMozcKeyEvent:&keyEvent]) {
    // Modifier flags change (not submitted to the server yet), or
    // unsupported key pressed.
    return NO;
  }

  // If the key event is turn on event, the key event has to be sent
  // to the server anyway.
  if (mode_ == mozc::commands::DIRECT && !mozcClient_->IsDirectModeCommand(keyEvent)) {
    // Yen sign special hack: although the current mode is DIRECT,
    // backslash is sent instead of yen sign for JIS yen key with no
    // modifiers.  This behavior is based on the configuration.
    if ([event keyCode] == kVK_JIS_Yen && [event modifierFlags] == 0 &&
        yenSignCharacter_ == mozc::config::Config::BACKSLASH) {
      [self commitText:"\\" client:sender];
      return YES;
    }
    return NO;
  }

  // Send the key event to the server actually
  Output output;

  if (isprint(keyEvent.key_code())) {
    [originalString_ appendFormat:@"%c", keyEvent.key_code()];
  }

  mozc::commands::Context context;
  if (suppressSuggestion_) {
    // TODO(komatsu, horo): Support Google Omnibox too.
    context.add_experimental_features("google_search_box");
  }
  if (hasWritingDirection_ && verticalWriting_) {
    context.set_vertical_writing(true);
  }
  keyEvent.set_mode(mode_);

  const bool secureEventInput =
      [self isSecureEventInputEnabledForContext];

  const bool canAcquireSurroundingContext =
      [composedString_ length] == 0 &&
      CanSelectedRange(clientBundle_) &&
      CanSurroundingText(clientBundle_);

  if (secureEventInput) {
    // Match the Windows password-scope privacy boundary. Do not inspect
    // application surrounding text while macOS Secure Event Input is active.
    context.set_input_field_type(mozc::commands::Context::PASSWORD);
  } else if (canAcquireSurroundingContext) {
    // Preserve the historical generic-context behavior as a best-effort path.
    [self fillSurroundingContext:&context client:sender];
  }

  // Zenz-specific acquisition is independently bounded, so a legacy generic
  // context failure (for example, a document longer than 1000 UTF-16 units)
  // must not suppress the TEST_SEND_KEY preflight.
  if (!secureEventInput && useZenzContextAcquisition_ &&
      canAcquireSurroundingContext) {
    Output testOutput;
    if (mozcClient_->TestSendKeyWithContext(keyEvent, context, &testOutput)) {
      const uint32_t precedingLength =
          testOutput.zenz_preceding_text_request_length();
      const uint32_t followingLength =
          testOutput.zenz_following_text_request_length();
      if (precedingLength > 0 || followingLength > 0) {
        [self fillZenzSurroundingContext:&context
                                  client:sender
                         precedingLength:precedingLength
                         followingLength:followingLength];
      }
    }
  }

  if (!mozcClient_->SendKeyWithContext(keyEvent, context, &output)) {
    return NO;
  }

  [self processOutput:&output client:sender];
  return output.consumed();
}

#pragma mark ControllerCallback
- (void)sendCommand:(const SessionCommand &)command {
  Output output;
  if (!mozcClient_->SendCommand(command, &output)) {
    return;
  }

  [self processOutput:&output client:[self client]];
}

- (void)outputResult:(const mozc::commands::Output &)output {
  if (!output.has_result()) {
    return;
  }
  [self commitText:output.result().value().c_str() client:[self client]];
}

#pragma mark callbacks
- (IBAction)reconversionClicked:(id)sender {
  SessionCommand command;
  command.set_type(SessionCommand::CONVERT_REVERSE);
  [self invokeReconvert:&command client:[self client]];
}

- (IBAction)configClicked:(id)sender {
  MacProcess::LaunchMozcTool("config_dialog");
}

- (IBAction)dictionaryToolClicked:(id)sender {
  MacProcess::LaunchMozcTool("dictionary_tool");
}

- (IBAction)registerWordClicked:(id)sender {
  [self launchWordRegisterTool:[self client]];
}

- (IBAction)aboutDialogClicked:(id)sender {
  MacProcess::LaunchMozcTool("about_dialog");
}

- (IBAction)checkForUpdatesClicked:(id)sender {
  // Mozlumi: the updater runs in its own process; the input method itself
  // never accesses the network.
  NSString *script = [[NSBundle mainBundle] pathForResource:@"mozlumi_update"
                                                     ofType:@"zsh"];
  if (script == nil) {
    LOG(ERROR) << "mozlumi_update.zsh is not found";
    return;
  }
  NSTask *task = [[NSTask alloc] init];
  task.executableURL = [NSURL fileURLWithPath:@"/bin/zsh"];
  task.arguments = @[ script, @"--manual" ];
  NSError *error = nil;
  if (![task launchAndReturnError:&error]) {
    LOG(ERROR) << "Failed to launch the updater: "
               << error.localizedDescription.UTF8String;
  }
}

- (IBAction)exportDebugLogClicked:(id)sender {
  // Mozlumi (1.3.4): the debug mode logs are encrypted for the developer and
  // saved on the Desktop.  The user sends the file by hand (by mail or DM);
  // the input method itself never accesses the network.
  NSDictionary *info = [[NSBundle mainBundle] infoDictionary];
  NSString *version = [info[@"CFBundleShortVersionString"] description];
  NSString *build = [info[@"MozlumiBuild"] description];
  if (version == nil) {
    version = @"unknown";
  }
  if (build == nil) {
    build = @"unknown";
  }
  const std::string header = absl::StrCat(
      "version: ", version.UTF8String, " build ", build.UTF8String, "\n",
      "macos: ",
      [[NSProcessInfo processInfo] operatingSystemVersionString].UTF8String,
      "\n", "debug_mode: ",
      mozc::renderer::IsCandidatePositionLogEnabled() ? "on" : "off", "\n",
      "exported: ", [[NSDate date] description].UTF8String, "\n");

  std::string bundle;
  if (!mozc::mac::BuildDebugLogBundle(mozc::SystemUtil::GetLoggingDirectory(),
                                      header, &bundle)) {
    ShowMozlumiMessage(
        @"書き出す不具合の記録がありません。\n\n"
        @"環境設定の「プライバシー」で「不具合を調べるための記録を残す"
        @"（デバッグモード）」をオンにして、不具合が起きたあとに、"
        @"もう一度書き出してください。");
    return;
  }

  std::string file_content;
  if (!mozc::mac::EncryptDebugLogBundle(mozc::mac::kMozlumiDebugPublicKey,
                                        bundle, &file_content)) {
    LOG(ERROR) << "Failed to encrypt the debug log";
    ShowMozlumiMessage(@"不具合の記録を暗号化できませんでした。");
    return;
  }

  NSURL *desktop = [[NSFileManager defaultManager]
                       URLsForDirectory:NSDesktopDirectory
                              inDomains:NSUserDomainMask]
                       .firstObject;
  if (desktop == nil) {
    ShowMozlumiMessage(@"デスクトップのフォルダが見つかりませんでした。");
    return;
  }
  NSDateFormatter *formatter = [[NSDateFormatter alloc] init];
  formatter.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
  formatter.dateFormat = @"yyyyMMdd_HHmmss";
  NSString *name =
      [NSString stringWithFormat:@"Mozlumi_debug_log_%@.mozlumilog",
                                 [formatter stringFromDate:[NSDate date]]];
  NSURL *url = [desktop URLByAppendingPathComponent:name];
  NSData *data = [NSData dataWithBytes:file_content.data()
                                length:file_content.size()];
  NSError *error = nil;
  if (![data writeToURL:url options:NSDataWritingAtomic error:&error]) {
    LOG(ERROR) << "Failed to save the debug log: "
               << error.localizedDescription.UTF8String;
    ShowMozlumiMessage(@"不具合の記録をデスクトップに保存できませんでした。");
    return;
  }
  [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
  NSString *const kSendByMail = @"メールで送る";
  AskMozlumiQuestion(
      [NSString
          stringWithFormat:
              @"不具合の記録を、開発者だけが読める形に暗号化して、"
              @"デスクトップに保存しました。\n\n%@\n\n"
              @"入力した文字そのものは入っていません"
              @"（使ったアプリの名前は入っています）。\n\n"
              @"「メールで送る」を押すと、メールアプリで新しいメールが"
              @"開きます（Mac の「メール」アプリでは、このファイルも"
              @"添付されます。ほかのメールアプリでは、Finder に表示した"
              @"このファイルをメールに添付してください）。送るかどうかは、"
              @"メールアプリで決めてください。",
              name],
      @[ kSendByMail, @"OK" ], ^(NSInteger button) {
        mozc::renderer::WriteCandidatePositionLog(
            absl::StrCat("imk debug-log dialog button=", button));
        // 1: the first button (kSendByMail).
        if (button == 1) {
          ComposeDebugLogMail(url, name);
        }
      });
}

+ (void)setGlobalRendererReceiver:(RendererReceiver *)rendererReceiver {
  gRendererReceiver = rendererReceiver;
}
@end

// An alias of MozcImkInputController for backward compatibility.
@implementation GoogleJapaneseInputController
@end
