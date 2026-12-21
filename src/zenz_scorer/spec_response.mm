#include "zenz_scorer/spec_response.h"

#import <Foundation/Foundation.h>

#include <cmath>
#include <utility>

namespace mozc::zenz_scorer {
namespace {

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

bool ParseSpecResponse(const std::string& json, size_t jobs, std::string* text,
                       std::vector<zenz::ZenzTypoBatchResult>* scores) {
  @autoreleasepool {
    NSData* data = [NSData dataWithBytes:json.data() length:json.size()];
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![root isKindOfClass:[NSDictionary class]]) return false;
    if (jobs == 0) return ReadText(root[@"content"], text);
    NSArray* rows = root[@"results"];
    if (![rows isKindOfClass:[NSArray class]] || rows.count != jobs) {
      return false;
    }
    std::vector<zenz::ZenzTypoBatchResult> parsed;
    for (id row in rows) {
      zenz::ZenzTypoBatchResult result;
      if (![row isKindOfClass:[NSDictionary class]] ||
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
