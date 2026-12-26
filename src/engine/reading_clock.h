// Copyright 2026 Curren Lumi Project
// Licensed under the same terms as Mozc.

#ifndef MOZC_ENGINE_READING_CLOCK_H_
#define MOZC_ENGINE_READING_CLOCK_H_

#include <chrono>

namespace mozc::engine {

#ifdef NDEBUG
using ReadingClock = std::chrono::steady_clock;
#else
// A slow debug build can exhaust the reading deadline while testing spelling
// or ranking. Only the current thread's reading budget uses the test clock.
// Enter deadlines, request timeouts and the search step limits are unchanged.
class ReadingClock {
 public:
  using time_point = std::chrono::steady_clock::time_point;

  static time_point now() {
    return frozen_ ? *frozen_ : std::chrono::steady_clock::now();
  }

 private:
  friend class ScopedReadingClockForTest;
  inline static thread_local const time_point* frozen_ = nullptr;
};

class ScopedReadingClockForTest {
 public:
  ScopedReadingClockForTest() : previous_(ReadingClock::frozen_) {
    ReadingClock::frozen_ = &current_;
  }
  ~ScopedReadingClockForTest() { ReadingClock::frozen_ = previous_; }
  ScopedReadingClockForTest(const ScopedReadingClockForTest&) = delete;
  ScopedReadingClockForTest& operator=(const ScopedReadingClockForTest&) = delete;

  void Advance(std::chrono::steady_clock::duration delta) { current_ += delta; }

 private:
  ReadingClock::time_point current_{};
  const ReadingClock::time_point* previous_;
};
#endif  // NDEBUG

}  // namespace mozc::engine

#endif  // MOZC_ENGINE_READING_CLOCK_H_
