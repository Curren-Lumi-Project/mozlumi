#ifndef MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_
#define MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_

#include <cstddef>
#include <string>
#include <vector>

#include "zenz/zenz_typo_batch.h"

namespace mozc::zenz_scorer {

// Zero jobs denotes generation. Reject the entire chunk on a malformed reply.
bool ParseSpecResponseCpp(const std::string& json, size_t jobs, std::string* text,
                          std::vector<zenz::ZenzTypoBatchResult>* scores);

bool ParseSpecResponse(const std::string& json, size_t jobs, std::string* text,
                       std::vector<zenz::ZenzTypoBatchResult>* scores);

}  // namespace mozc::zenz_scorer

#endif  // MOZC_ZENZ_SCORER_SPEC_RESPONSE_H_
