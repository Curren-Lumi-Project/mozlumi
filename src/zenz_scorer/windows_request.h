// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#ifndef MOZC_ZENZ_SCORER_WINDOWS_REQUEST_H_
#define MOZC_ZENZ_SCORER_WINDOWS_REQUEST_H_

#include <chrono>
#include <cstdint>

namespace mozc::zenz_scorer {

// Capture errors before closing WinHTTP handles, which may change last-error.
// A legacy scoring batch can make several calls within one request.
class WindowsHttpFailure {
 public:
  static constexpr uint32_t kTimeout = 12002;
  void RecordWinHttp(uint32_t code) { timed_out_ |= code == kTimeout; }
  void RecordHttpStatus(uint32_t code) { timed_out_ |= code == 408; }
  bool timed_out() const { return timed_out_; }

 private:
  bool timed_out_ = false;
};

inline std::chrono::steady_clock::time_point ResponseDeadline(
    std::chrono::steady_clock::time_point now) {
  return now + std::chrono::seconds(1);
}

}  // namespace mozc::zenz_scorer

#endif  // MOZC_ZENZ_SCORER_WINDOWS_REQUEST_H_
