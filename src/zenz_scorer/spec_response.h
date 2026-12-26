#ifndef MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_
#define MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_

#include <cstddef>
#include <string>
#include <vector>

#include "zenz/zenz_typo_batch.h"

namespace mozc::zenz_scorer {

inline constexpr int kLlamaContextTokens = 512;

// A legacy /completion retry must fit the same prompt + output budget as
// spec, even when the server stops early or shifts its context window.
bool IsCompleteLlamaResponseCpp(const std::string& json, int reserved);
bool IsCompleteLlamaResponse(const std::string& json, int reserved);

// Zero jobs denotes generation. Reject the entire chunk on a malformed reply.
bool ParseSpecResponseCpp(const std::string& json, size_t jobs, std::string* text,
                          std::vector<zenz::ZenzTypoBatchResult>* scores);

bool ParseSpecResponse(const std::string& json, size_t jobs, std::string* text,
                       std::vector<zenz::ZenzTypoBatchResult>* scores);

}  // namespace mozc::zenz_scorer

#endif  // MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_
