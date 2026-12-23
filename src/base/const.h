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

#ifndef MOZC_BASE_CONST_H_
#define MOZC_BASE_CONST_H_

namespace mozc {
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
inline constexpr char kProductNameInEnglish[] = "Google Japanese Input";
#define kProductPrefix "GoogleJapaneseInput"
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
inline constexpr char kProductNameInEnglish[] = "Mozlumi";
#define kProductPrefix "Mozlumi"
#else  // GOOGLE_JAPANESE_INPUT_BUILD
inline constexpr char kProductNameInEnglish[] = "Mozc";
#define kProductPrefix "Mozc"
#endif  // GOOGLE_JAPANESE_INPUT_BUILD

inline constexpr char kVersionRewriterVersionPrefix[] = kProductPrefix "-";

// Mozlumi: macOS identity. Kept separate from Mozc/Mozkey so that Mozlumi can
// be installed side by side with them. Must match MACOS_APP_NAME and
// MACOS_BUNDLE_ID_PREFIX in config.bzl.
#define kMozlumiMacAppName "Mozlumi"
#define kMozlumiMacBundleIdPrefix "blog.curren-lumi.inputmethod.Mozlumi"

#if defined(_WIN32)
// Safe length of IME name in terms of IME_ESC_IME_NAME request.
// See http://msdn.microsoft.com/en-us/library/dd318166.aspx for details.
inline constexpr int kSafeIMENameLengthForNTInTchars = 64;

// UIWnd class name (including the null terminator) for the IMM32 can be up to
// 16 TCHARs.
inline constexpr int kIMEUIwndClassNameLimitInTchars = 16;

inline constexpr wchar_t kDefaultKeyboardLayout[] = L"00000411";

#ifdef GOOGLE_JAPANESE_INPUT_BUILD
inline constexpr char kCompanyNameInEnglish[] = "Google";
// Use Local prefix so that modules running under AppContainer can access.
inline constexpr char kEventPathPrefix[] = "Local\\GoogleJapaneseInput.event.";
inline constexpr char kMutexPathPrefix[] = "Local\\GoogleJapaneseInput.mutex.";
inline constexpr char kMozcServerName[] = "GoogleIMEJaConverter.exe";
inline constexpr char kIMEFile[] = "GIMEJa.ime";
inline constexpr char kMozcTIP32[] = "GoogleIMEJaTIP32.dll";
inline constexpr char kMozcTIP64[] = "GoogleIMEJaTIP64.dll";
inline constexpr char kMozcTIP64X[] = "GoogleIMEJaTIP64X.dll";
inline constexpr char kMozcBroker[] = "GoogleIMEJaBroker.exe";
inline constexpr char kMozcTool[] = "GoogleIMEJaTool.exe";
inline constexpr char kMozcRenderer[] = "GoogleIMEJaRenderer.exe";
inline constexpr char kMozcCacheServiceExeName[] =
    "GoogleIMEJaCacheService.exe";
inline constexpr wchar_t kMozcCacheServiceName[] = L"GoogleIMEJaCacheService";
inline constexpr wchar_t kMessageReceiverMessageName[] =
    L"googlejapaneseinput.renderer.message";
inline constexpr wchar_t kMessageReceiverClassName[] =
    L"googlejapaneseinput.renderer.window";
inline constexpr wchar_t kCandidateWindowClassName[] =
    L"GoogleJapaneseInputCandidateWindow";
inline constexpr wchar_t kCompositionWindowClassName[] =
    L"GoogleJapaneseInputCompositionWindow";
inline constexpr wchar_t kIndicatorWindowClassName[] =
    L"GoogleJapaneseInputIndicatorWindow";
inline constexpr wchar_t kInfolistWindowClassName[] =
    L"GoogleJapaneseInpuInfolistWindow";
// This UIWnd class name should be used by and only by the actual IMM32
// version.  Make sure that |kIMEUIWndClassName| is different from
// |kDummyIMEUIWndClassName| so that the dummy IME and the actual IME can
// coexist in the same process.  Such a situation is not pleasant but may occur
// in existing processes during silent / background upgrading.
// Please note IMM32 caches UIWnd class name (probably per window station).
// Whenever you rename it, restart Windows before testing.
inline constexpr wchar_t kIMEUIWndClassName[] = L"GIMEJaUIWindow";
inline constexpr char kIPCPrefix[] = "\\\\.\\pipe\\googlejapaneseinput.";
inline constexpr wchar_t kCandidateUIDescription[] =
    L"GoogleJapaneseInputCandidateUI";
inline constexpr wchar_t kConfigurationDisplayname[] =
    L"GoogleJapaneseInput Configuration";
inline constexpr wchar_t kMozcRegKey[] =
    L"Software\\Google\\Google Japanese Input";
inline constexpr wchar_t kElevatedProcessDisabledKey[] =
    L"Software\\Policies\\Google\\Google Japanese Input\\Preferences";
#else   // !GOOGLE_JAPANESE_INPUT_BUILD
// Mozlumi: Windows identity. Every name below is kept separate from
// Mozc/Mozkey (which use "Mozc" names on Windows) so that Mozlumi can be
// installed side by side with them. Keep the file names in sync with
// executable_name_map in BUILD.bazel files and installer_oss_64bit.wxs.
inline constexpr char kCompanyNameInEnglish[] = "Curren Lumi Project";
// Use Local prefix so that modules running under AppContainer can access.
inline constexpr char kEventPathPrefix[] = "Local\\Mozlumi.event.";
inline constexpr char kMutexPathPrefix[] = "Local\\Mozlumi.mutex.";
inline constexpr char kMozcServerName[] = "mozlumi_server.exe";
inline constexpr char kIMEFile[] = "mozlumi_ja.ime";
inline constexpr char kMozcTIP32[] = "mozlumi_tip32.dll";
inline constexpr char kMozcTIP64[] = "mozlumi_tip64.dll";
inline constexpr char kMozcTIP64X[] = "mozlumi_tip64x.dll";
inline constexpr char kMozcBroker[] = "mozlumi_broker.exe";
inline constexpr char kMozcTool[] = "mozlumi_tool.exe";
inline constexpr char kMozcRenderer[] = "mozlumi_renderer.exe";
inline constexpr char kMozcCacheServiceExeName[] = "mozlumi_cache_service.exe";
inline constexpr wchar_t kMozcCacheServiceName[] = L"MozlumiCacheService";
inline constexpr wchar_t kMessageReceiverMessageName[] =
    L"mozlumi.renderer.message";
inline constexpr wchar_t kMessageReceiverClassName[] =
    L"mozlumi.renderer.window";
inline constexpr wchar_t kCandidateWindowClassName[] =
    L"MozlumiCandidateWindow";
inline constexpr wchar_t kCompositionWindowClassName[] =
    L"MozlumiCompositionWindow";
inline constexpr wchar_t kIndicatorWindowClassName[] =
    L"MozlumiIndicatorWindow";
inline constexpr wchar_t kInfolistWindowClassName[] = L"MozlumiInfolistWindow";
// Must fit in kIMEUIwndClassNameLimitInTchars including the null terminator.
inline constexpr wchar_t kIMEUIWndClassName[] = L"MozlumiUIWindow";
inline constexpr char kIPCPrefix[] = "\\\\.\\pipe\\mozlumi.";
inline constexpr wchar_t kCandidateUIDescription[] = L"MozlumiCandidateUI";
inline constexpr wchar_t kConfigurationDisplayname[] =
    L"Mozlumi Configuration";
inline constexpr wchar_t kMozcRegKey[] =
    L"Software\\Curren Lumi Project\\Mozlumi";
inline constexpr wchar_t kElevatedProcessDisabledKey[] =
    L"Software\\Policies\\Curren Lumi Project\\Mozlumi\\Preferences";
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
// Mozlumi: the folder name of the install directory (under Program Files) and
// of the user profile directory (under LocalLow) on Windows.
#define kMozlumiWinProductName "Mozlumi"
// Mozlumi: the installed name of the Zenz scorer on Windows.
inline constexpr char kMozlumiZenzScorerExeName[] = "mozlumi_zenz_scorer.exe";
#elif defined(__APPLE__)
inline constexpr char kMozcServerName[] = kProductPrefix "Converter.app";
inline constexpr char kMozcRenderer[] = kProductPrefix "Renderer.app";
inline constexpr char kMozcTool[] = kProductPrefix "Tool.app";
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
inline constexpr char kEventPathPrefix[] = "GoogleJapaneseInput.event.";
#else   // GOOGLE_JAPANESE_INPUT_BUILD
inline constexpr char kEventPathPrefix[] = "Mozc.event.";
#endif  // GOOGLE_JAPANESE_INPUT_BUILD
#elif defined(__linux__) && !defined(__ANDROID__) && !defined(OS_CHROMEOS)
inline constexpr char kMozcServerName[] = "mozlumi_server";
inline constexpr char kMozcRenderer[] = "mozlumi_renderer";
inline constexpr char kMozcTool[] = "mozlumi_tool";
inline constexpr char kEventPathPrefix[] = "mozlumi.event.";
#else
inline constexpr char kMozcServerName[] = "mozc_server";
inline constexpr char kMozcRenderer[] = "mozc_renderer";
inline constexpr char kEventPathPrefix[] = "mozc.event.";
inline constexpr char kMozcTool[] = "mozc_tool";
#endif  // _WIN32, __APPLE__, or else

inline constexpr char kWordRegisterEnvironmentName[] =
    "default_entry_of_word_register";
inline constexpr char kWordRegisterEnvironmentReadingName[] =
    "default_reading_entry_of_word_register";
}  // namespace mozc

#endif  // MOZC_BASE_CONST_H_
