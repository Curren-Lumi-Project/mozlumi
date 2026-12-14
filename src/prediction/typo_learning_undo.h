// Copyright 2026 Curren Lumi Project.
// Licensed under the same terms as Mozc.

#ifndef MOZC_PREDICTION_TYPO_LEARNING_UNDO_H_
#define MOZC_PREDICTION_TYPO_LEARNING_UNDO_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace mozc::prediction {

// Only synchronous store writes made by a commit belong to its Undo entry.
// Capture does not span events and nested captures restore their caller.
// The two production stores have process lifetime.
class TypoLearningUndo {
 public:
  using Actions = std::vector<std::function<void()>>;
  class Capture {
   public:
    explicit Capture(const std::shared_ptr<Actions>& actions)
        : previous_(std::exchange(active_, actions)) {}
    ~Capture() { active_ = std::move(previous_); }
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

   private:
    std::shared_ptr<Actions> previous_;
  };

  static void Revert(Actions& actions) {
    for (auto it = actions.rbegin(); it != actions.rend(); ++it) {
      (*it)();
    }
    actions.clear();
  }

  // Called under the store mutex, immediately before mutating a key.
  // Keep just the affected hashed entry or edit count, never the typed text.
  // Do not restore stale state over a clear or a newer session's learning.
  template <class Map, class Save>
  void BeforeChange(std::mutex& mutex, Map& values,
                    const typename Map::key_type& key, Save save) {
    const uint64_t previous = current_;
    const uint64_t revision = current_ = ++sequence_;
    if (!active_) return;
    std::optional<typename Map::mapped_type> old;
    if (const auto it = values.find(key); it != values.end()) {
      old = it->second;
    }
    active_->emplace_back([this, &mutex, &values, key, old = std::move(old),
                           previous, revision, save] {
      std::lock_guard<std::mutex> lock(mutex);
      if (current_ != revision) return;
      if (old) {
        values[key] = *old;
      } else {
        values.erase(key);
      }
      current_ = previous;
      save();
    });
  }

  void Invalidate() { current_ = ++sequence_; }

 private:
  static inline thread_local std::shared_ptr<Actions> active_;
  uint64_t sequence_ = 0;
  uint64_t current_ = 0;
};

}  // namespace mozc::prediction

#endif  // MOZC_PREDICTION_TYPO_LEARNING_UNDO_H_
