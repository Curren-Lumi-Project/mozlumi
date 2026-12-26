#include "zenz_scorer/spec_response.h"

#import <Foundation/Foundation.h>

#include <cmath>
#include <utility>

namespace mozc::zenz_scorer {
namespace {

bool Complete(id row) {
  if (![row isKindOfClass:[NSDictionary class]]) return false;
  id stop = row[@"stop_type"];
  return (!stop || [stop isEqual:@"eos"] || [stop isEqual:@"word"]) &&
         (!row[@"truncated"] || row[@"truncated"] == (__bridge id)kCFBooleanFalse);
}

bool ReadText(id value, std::string* out) {
  if (![value isKindOfClass:[NSString class]]) return false;
  NSData* utf8 = [value dataUsingEncoding:NSUTF8StringEncoding];
  if (!utf8 || utf8.length > 8192) return false;
  out->clear();
  if (utf8.length) {
    out->assign(static_cast<const char*>(utf8.bytes), utf8.length);
  }
  // The local batch response uses tabs and newlines as field separators.
  return out->find_first_of("\0\t\r\n", 0, 4) == std::string::npos;
}

bool ReadLogprob(id value, double* out) {
  if (![value isKindOfClass:[NSNumber class]] ||
      CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID()) {
    return false;
  }
  *out = [value doubleValue];
  return std::isfinite(*out) && *out <= 0 && *out >= -1e9;
}

}  // namespace

bool IsCompleteLlamaResponse(const std::string& json, int reserved) {
  @autoreleasepool {
    NSData* data = [NSData dataWithBytes:json.data() length:json.size()];
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (!Complete(root) || reserved <= 0 || reserved > kLlamaContextTokens) {
      return false;
    }
    id count = root[@"tokens_evaluated"];
    if (!count) return true;
    if (![count isKindOfClass:[NSNumber class]] ||
        CFGetTypeID((__bridge CFTypeRef)count) == CFBooleanGetTypeID() ||
        CFNumberIsFloatType((__bridge CFNumberRef)count)) {
      return false;
    }
    const long long n = [count longLongValue];
    return n >= 0 && n <= kLlamaContextTokens - reserved;
  }
}

bool ParseSpecResponse(const std::string& json, size_t jobs, std::string* text,
                       std::vector<zenz::ZenzTypoBatchResult>* scores) {
  if (json.size() > 65536 || json.find('\0') != std::string::npos) {
    return false;
  }
  @autoreleasepool {
    NSData* data = [NSData dataWithBytes:json.data() length:json.size()];
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (!Complete(root)) return false;
    if (jobs == 0) return ReadText(root[@"content"], text);
    NSArray* rows = root[@"results"];
    if (![rows isKindOfClass:[NSArray class]] || rows.count != jobs) {
      return false;
    }
    std::vector<zenz::ZenzTypoBatchResult> parsed;
    for (id row in rows) {
      zenz::ZenzTypoBatchResult result;
      if (!Complete(row) ||
          row[@"ok"] != (__bridge id)kCFBooleanTrue ||
          !ReadLogprob(row[@"forced_logprob"], &result.forced_logprob) ||
          !ReadLogprob(row[@"value_logprob"], &result.value_logprob) ||
          !ReadText(row[@"value"], &result.value)) {
        return false;
      }
      result.ok = true;
      parsed.push_back(std::move(result));
    }
    *scores = std::move(parsed);
    return true;
  }
}

}  // namespace mozc::zenz_scorer
