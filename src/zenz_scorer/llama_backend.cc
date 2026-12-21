#include "zenz_scorer/llama_backend.h"

#if defined(_WIN32)
#error "llama_backend.cc must not be built on Windows"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "zenz/zenz_typo_batch.h"
#include "zenz/zenz_wire_protocol.h"
#include "zenz_scorer/llama_http_client.h"

namespace mozc {
namespace zenz_scorer {
namespace {

PosixZenzResponse ConvertResponse(
    LlamaHttpCompletionResponse completion) {
  PosixZenzResponse response;
  response.value = std::move(completion.value);
  response.debug = completion.debug.empty() ? "llama_http_unknown"
                                            : std::move(completion.debug);

  switch (completion.status) {
    case LlamaHttpCompletionStatus::kOk:
      response.status = ::mozc::zenz::kZenzWireStatusOk;
      break;
    case LlamaHttpCompletionStatus::kTimeout:
      response.status = ::mozc::zenz::kZenzWireStatusTimeout;
      response.value.clear();
      break;
    case LlamaHttpCompletionStatus::kError:
      response.status = ::mozc::zenz::kZenzWireStatusError;
      response.value.clear();
      break;
  }
  return response;
}

std::string EscapeGbnfLiteral(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    if (c == '\\' || c == '"') {
      out.push_back('\\');
    }
    out.push_back(c);
  }
  return out;
}

int Utf8Chars(const std::string& text) {
  int count = 0;
  for (const char c : text) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) {
      ++count;
    }
  }
  return count;
}

std::string TrimAscii(std::string text) {
  const auto space = [](char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  while (!text.empty() && space(text.back())) text.pop_back();
  size_t start = 0;
  while (start < text.size() && space(text[start])) ++start;
  return text.substr(start);
}

using Clock = std::chrono::steady_clock;
using zenz::ZenzTypoBatchResult;

uint32_t RemainingMsec(Clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
      deadline - Clock::now());
  // The HTTP client clamps timeouts to at least 50 ms.
  return left.count() < 50 ? 0 : static_cast<uint32_t>(left.count());
}

// Leave at least half of the remaining time for a legacy retry.
uint32_t SpecBudget(uint32_t remaining) {
  return remaining < 100 ? 0 : std::min<uint32_t>(remaining / 2, 2000);
}

ZenzTypoBatchResult ScoreByGrammar(const LlamaBackendOptions& options,
                                   const SpecScoreJob& job,
                                   Clock::time_point deadline) {
  const uint32_t remaining = RemainingMsec(deadline);
  if (!remaining) return {};
  ZenzTypoBatchResult result;
  const std::string& f = job.forced;
  LlamaHttpCompletionRequest completion_request;
  completion_request.port = options.port;
  completion_request.api_key = options.api_key;
  completion_request.n_predict =
      std::min(256, options.n_predict + Utf8Chars(f));
  completion_request.timeout_msec = remaining;
  completion_request.max_output_chars = 256;
  completion_request.prompt = job.prompt;
  // The forced part, then the conversion (anything but newlines and the
  // Zenz markers U+EE00..U+EE0F).
  completion_request.grammar = "root ::= \"" + EscapeGbnfLiteral(f) +
                               "\" [^\\n\\r\\uee00-\\uee0f]*";
  completion_request.n_probs = 1;
  const LlamaHttpCompletionResponse completion =
      PostLlamaHttpCompletion(completion_request);
  if (completion.status == LlamaHttpCompletionStatus::kOk &&
      completion.value.compare(0, f.size(), f) == 0) {
    size_t consumed = 0;
    for (const LlamaHttpTokenLogprob& token : completion.token_logprobs) {
      if (consumed < f.size()) {
        result.forced_logprob += token.logprob;
      } else if (consumed + token.bytes <= completion.value.size()) {
        result.value_logprob += token.logprob;
      }
      consumed += token.bytes;
    }
    if (consumed >= f.size()) {
      result.ok = true;
      result.value = TrimAscii(completion.value.substr(f.size()));
    }
  }
  return result;
}

bool NeedsGrammarCheck(const std::vector<ZenzTypoBatchResult>& scores,
                       uint32_t threshold) {
  if (!threshold || scores.size() < 2) return false;
  // Compare what session.cc receives after rounding each score to four
  // decimals. The Build 114 corpus saw up to 0.0585 difference between spec
  // and grammar margins. Recheck within 0.08 to cover that observed drift.
  constexpr int64_t kRecheckWidth = 800;
  std::vector<ZenzTypoBatchResult> pair;
  if (!zenz::DecodeZenzTypoBatchResponse(
          zenz::EncodeZenzTypoBatchResponse({scores[0], scores[1]}), &pair)) {
    return true;
  }
  const auto total = [](const ZenzTypoBatchResult& r) {
    return std::llround((r.forced_logprob + r.value_logprob) * 10000);
  };
  return std::abs(total(pair[1]) - total(pair[0]) - threshold) < kRecheckWidth;
}

PosixZenzResponse RunTypoBatch(const LlamaBackendOptions& options,
                               const PosixZenzRequest& request,
                               const std::string& prefix,
                               const std::vector<std::string>& forced) {
  const uint32_t budget = request.timeout_msec > 200
                              ? request.timeout_msec - 100
                              : request.timeout_msec;
  const auto deadline = Clock::now() + std::chrono::milliseconds(budget);
  std::vector<SpecScoreJob> jobs(forced.size());
  for (size_t i = 0; i < jobs.size(); ++i) {
    zenz::SplitZenzTypoBatchJob(prefix, forced[i], &jobs[i].prompt,
                                &jobs[i].forced);
  }
  std::vector<ZenzTypoBatchResult> results;
  bool rechecked = false;
  while (request.spec_score && options.n_predict == 64 &&
         results.size() < jobs.size()) {
    LlamaHttpCompletionRequest http;
    http.timeout_msec = SpecBudget(RemainingMsec(deadline));
    if (!http.timeout_msec) break;
    http.port = options.port;
    http.api_key = options.api_key;
    const size_t first = results.size();
    const size_t end = std::min(first + 16, jobs.size());
    http.score_jobs.assign(jobs.begin() + first, jobs.begin() + end);
    auto reply = PostLlamaHttpCompletion(http);
    if (reply.status != LlamaHttpCompletionStatus::kOk ||
        reply.scores.size() != end - first) {
      break;
    }
    if (first == 0 &&
        NeedsGrammarCheck(reply.scores, request.rank_threshold_1e4)) {
      // Do not use unconfirmed scores when either retry times out.
      rechecked = true;
      for (size_t i = 0; i < 2; ++i) {
        reply.scores[i] = ScoreByGrammar(options, jobs[i], deadline);
      }
    }
    results.insert(results.end(), reply.scores.begin(), reply.scores.end());
  }
  // Old worker, disabled endpoint, overload, malformed response or timeout:
  // retain completed chunks and retry only the unfinished jobs in order.
  const bool fallback = request.spec_score && results.size() < jobs.size();
  while (results.size() < jobs.size()) {
    results.push_back(ScoreByGrammar(options, jobs[results.size()], deadline));
  }
  const auto succeeded = std::count_if(results.begin(), results.end(),
                                      [](const auto& r) { return r.ok; });
  PosixZenzResponse response;
  response.status = zenz::kZenzWireStatusOk;
  response.value = zenz::EncodeZenzTypoBatchResponse(results);
  response.debug = "typo_batch_" + std::to_string(succeeded) + "_of_" +
                   std::to_string(forced.size());
  if (request.spec_score) {
    response.debug += fallback ? "_fallback" : "_spec";
    if (rechecked) response.debug += "_recheck";
  }
  return response;
}

}  // namespace

PosixZenzBackend CreateLlamaHttpBackend(LlamaBackendOptions options) {
  return [options = std::move(options)](
             const PosixZenzRequest& request) -> PosixZenzResponse {
    std::string batch_prefix;
    std::vector<std::string> batch_forced;
    if (::mozc::zenz::DecodeZenzTypoBatchPrompt(request.prompt, &batch_prefix,
                                                &batch_forced)) {
      return RunTypoBatch(options, request, batch_prefix, batch_forced);
    }
    LlamaHttpCompletionRequest completion_request;
    completion_request.port = options.port;
    completion_request.api_key = options.api_key;
    completion_request.n_predict = options.n_predict;
    completion_request.timeout_msec = request.timeout_msec;
    completion_request.max_output_chars = request.max_output_chars;
    completion_request.prompt = request.prompt;
    if (request.spec_score) {
      PosixZenzResponse error;
      error.debug = "invalid_score_batch";
      return error;
    }
    const uint32_t attempt = SpecBudget(request.timeout_msec);
    if (attempt && !request.draft.empty() && options.n_predict == 64 &&
        request.max_output_chars >= 64) {
      const auto deadline =
          Clock::now() + std::chrono::milliseconds(request.timeout_msec);
      completion_request.draft = request.draft;
      completion_request.timeout_msec = attempt;
      auto reply = PostLlamaHttpCompletion(completion_request);
      if (reply.status == LlamaHttpCompletionStatus::kOk) {
        return ConvertResponse(std::move(reply));
      }
      completion_request.draft.clear();
      completion_request.timeout_msec = RemainingMsec(deadline);
      if (!completion_request.timeout_msec) {
        PosixZenzResponse timeout;
        timeout.status = zenz::kZenzWireStatusTimeout;
        timeout.debug = "spec_timeout";
        return timeout;
      }
      auto retry = ConvertResponse(PostLlamaHttpCompletion(completion_request));
      if (retry.status == zenz::kZenzWireStatusOk) retry.debug = "fallback";
      return retry;
    }
    return ConvertResponse(PostLlamaHttpCompletion(completion_request));
  };
}

}  // namespace zenz_scorer
}  // namespace mozc
