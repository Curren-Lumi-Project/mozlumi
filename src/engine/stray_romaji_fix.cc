#include "engine/stray_romaji_fix.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"

namespace mozc {
namespace engine {
namespace {

// Decodes UTF-8. An invalid byte becomes U+FFFD.
std::vector<char32_t> DecodeUtf8(absl::string_view s) {
  std::vector<char32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    size_t len = 1;
    char32_t cp = 0xFFFD;
    if (c < 0x80) {
      cp = c;
    } else if ((c & 0xE0) == 0xC0) {
      len = 2;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
    }
    if (len > 1) {
      if (i + len > s.size()) {
        len = 1;
      } else {
        cp = c & (0xFF >> (len + 1));
        for (size_t k = 1; k < len; ++k) {
          const unsigned char cc = static_cast<unsigned char>(s[i + k]);
          if ((cc & 0xC0) != 0x80) {
            cp = 0xFFFD;
            len = 1;
            break;
          }
          cp = (cp << 6) | (cc & 0x3F);
        }
      }
    }
    out.push_back(cp);
    i += len;
  }
  return out;
}

// Returns the half-width lower-case letter, or 0.
char LowerLatin(char32_t cp) {
  if (cp >= U'a' && cp <= U'z') {
    return static_cast<char>(cp);
  }
  if (cp >= 0xFF41 && cp <= 0xFF5A) {  // ａ-ｚ
    return static_cast<char>('a' + (cp - 0xFF41));
  }
  return 0;
}

bool IsUpperLatin(char32_t cp) {
  return (cp >= U'A' && cp <= U'Z') || (cp >= 0xFF21 && cp <= 0xFF3A);
}

bool IsKana(char32_t cp) { return cp >= 0x3041 && cp <= 0x30FF; }

bool IsLatin(char32_t cp) { return LowerLatin(cp) != 0 || IsUpperLatin(cp); }

constexpr absl::string_view kQwertyRows[] = {"qwertyuiop", "asdfghjkl",
                                             "zxcvbnm"};

// Letters next to `c` on a QWERTY keyboard.
std::string QwertyNeighbors(char c) {
  std::string result;
  auto add = [&](char d) {
    if (d != c && result.find(d) == std::string::npos) {
      result.push_back(d);
    }
  };
  for (size_t r = 0; r < 3; ++r) {
    const size_t pos = kQwertyRows[r].find(c);
    if (pos == absl::string_view::npos) {
      continue;
    }
    const absl::string_view row = kQwertyRows[r];
    if (pos > 0) add(row[pos - 1]);
    if (pos + 1 < row.size()) add(row[pos + 1]);
    // The row above is shifted half a key to the left.
    if (r > 0) {
      const absl::string_view up = kQwertyRows[r - 1];
      if (pos < up.size()) add(up[pos]);
      if (pos + 1 < up.size()) add(up[pos + 1]);
    }
    if (r + 1 < 3) {
      const absl::string_view down = kQwertyRows[r + 1];
      if (pos > 0 && pos - 1 < down.size()) add(down[pos - 1]);
      if (pos < down.size()) add(down[pos]);
    }
  }
  return result;
}

// "," and "." next to `c` (the bottom row: m , .  under k l).
absl::string_view PunctuationNeighbors(char c) {
  switch (c) {
    case 'm':
    case 'k':
      return ",";
    case 'l':
      return ",.";
    default:
      return "";
  }
}

}  // namespace

size_t AlphabetWordPrefixLength(absl::string_view text) {
  const std::vector<char32_t> cps = DecodeUtf8(text);
  size_t end = 0;
  size_t i = 0;
  while (i < cps.size()) {
    if (!IsLatin(cps[i])) {
      ++i;
      continue;
    }
    // Build 95: one width only ("ChiFi" and the romaji left "ｋ" after it are
    // two runs).
    const bool full_width = cps[i] >= 0xFF00;
    size_t j = i;
    bool has_upper = false;
    while (j < cps.size() && IsLatin(cps[j]) &&
           (cps[j] >= 0xFF00) == full_width) {
      has_upper = has_upper || IsUpperLatin(cps[j]);
      ++j;
    }
    if (has_upper) {
      end = j;
    }
    i = j;
  }
  return end;
}

bool HasLatinFrom(absl::string_view text, size_t start) {
  const std::vector<char32_t> cps = DecodeUtf8(text);
  for (size_t i = start; i < cps.size(); ++i) {
    if (IsLatin(cps[i])) {
      return true;
    }
  }
  return false;
}

bool HasLatinAfterAlphabetWords(absl::string_view text) {
  return HasLatinFrom(text, AlphabetWordPrefixLength(text));
}

std::string StrayRomajiLetters(absl::string_view preedit) {
  const std::vector<char32_t> cps = DecodeUtf8(preedit);
  std::string letters;
  for (size_t i = AlphabetWordPrefixLength(preedit); i < cps.size(); ++i) {
    if (const char c = LowerLatin(cps[i]); c != 0) {
      letters.push_back(c);
    }
  }
  return letters;
}

bool HasExpandedLatinWord(absl::string_view key, absl::string_view value) {
  if (!HasLatinAfterAlphabetWords(key)) return false;
  // A letter left in the reading can be full width. Only an ASCII word in
  // the conversion is evidence of dictionary expansion.
  size_t longest = 0;
  size_t run = 0;
  const auto reading = DecodeUtf8(key);
  const size_t prefix = AlphabetWordPrefixLength(key);
  for (size_t i = prefix; i < reading.size(); ++i) {
    run = IsLatin(reading[i]) ? run + 1 : 0;
    longest = std::max(longest, run);
  }
  run = 0;
  const auto surface = DecodeUtf8(value);
  // Ignore an intentional alphabet prefix only if it was actually preserved.
  const auto fold = [](char32_t cp) {
    return IsLatin(cp) && cp >= U'Ａ' ? cp - (U'Ａ' - U'A') : cp;
  };
  const bool kept =
      prefix <= surface.size() &&
      std::equal(reading.begin(), reading.begin() + prefix, surface.begin(),
                 [&](char32_t a, char32_t b) { return fold(a) == fold(b); });
  for (size_t i = kept ? prefix : 0; i < surface.size(); ++i) {
    const char32_t c = surface[i];
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    run = letter ? run + 1 : 0;
    if (run > longest) return true;
  }
  return false;
}

bool HasStrayRomaji(absl::string_view preedit) {
  // Mozlumi (Build 94): only what follows the last word typed in the
  // alphabet on purpose ("まあChiFiしじょう…もあrだろう"). Until Build 93, a
  // capital letter anywhere turned the Enter fixes off.
  const std::vector<char32_t> all = DecodeUtf8(preedit);
  const std::vector<char32_t> cps(
      all.begin() +
          static_cast<std::ptrdiff_t>(AlphabetWordPrefixLength(preedit)),
      all.end());
  bool has_kana = false;
  size_t letters = 0;
  for (const char32_t cp : cps) {
    if (LowerLatin(cp) != 0) {
      ++letters;
    } else if (IsKana(cp)) {
      has_kana = true;
    }
  }
  if (letters == 0 || !has_kana) {
    return false;
  }
  // Letters typed on purpose. Laughing: a run of "w" at the end ("くさｗ").
  size_t trailing_w = 0;
  for (auto it = cps.rbegin(); it != cps.rend() && LowerLatin(*it) == 'w';
       ++it) {
    ++trailing_w;
  }
  const size_t before_w = cps.size() - trailing_w;
  size_t on_purpose = trailing_w;
  // Mozlumi (Build 86): "おk" (OK) at the end or before a character that is
  // neither kana nor a letter ("おk、あと", "これでおk", "おk！"), not only the
  // whole "おk". Before kana it may be a typo ("おkった" for "okutta").
  for (size_t i = 1; i < before_w; ++i) {
    if (cps[i - 1] != U'お' || LowerLatin(cps[i]) != 'k') {
      continue;
    }
    if (i + 1 == before_w ||
        (!IsKana(cps[i + 1]) && LowerLatin(cps[i + 1]) == 0)) {
      ++on_purpose;
    }
  }
  return on_purpose < letters;
}

std::vector<StrayRomajiEdit> GenerateStrayRomajiEdits(
    absl::string_view raw, absl::string_view stray_letters) {
  constexpr size_t kMaxRawLength = 64;
  constexpr absl::string_view kVowels = "aiueo";
  std::vector<StrayRomajiEdit> edits;
  if (raw.empty() || raw.size() > kMaxRawLength || stray_letters.empty()) {
    return edits;
  }
  for (const char c : raw) {
    if (c < 0x21 || c > 0x7E) {
      return edits;
    }
  }
  // Positions of the stray letters, from the end (a trailing letter is the
  // most common).
  std::vector<size_t> positions;
  for (size_t i = raw.size(); i > 0; --i) {
    const char c = raw[i - 1];
    if (c >= 'a' && c <= 'z' &&
        stray_letters.find(c) != absl::string_view::npos) {
      positions.push_back(i - 1);
    }
  }
  if (positions.empty()) {
    return edits;
  }

  std::unordered_set<std::string> seen = {std::string(raw)};
  auto add = [&](std::string romaji, StrayRomajiEdit::Type type, float cost,
                 std::string label) {
    if (!seen.insert(romaji).second) {
      return;
    }
    StrayRomajiEdit edit;
    edit.romaji = std::move(romaji);
    edit.type = type;
    edit.cost = cost;
    edit.edit = std::move(label);
    edits.push_back(std::move(edit));
  };
  const std::string s(raw);

  // A missed vowel, after the letter first ("dakra" -> "dakara").
  // Mozlumi (Build 85): the label has the letter ("i:ka" after it, "i:ak"
  // before it). With "i:a" only, the habit of a missed "a" after "k"
  // ("dakra") also made "dakeda" cheaper for "daked" (Build 84).
  for (const size_t i : positions) {
    for (const size_t at : {i + 1, i}) {
      for (const char v : kVowels) {
        std::string romaji = s;
        romaji.insert(at, 1, v);
        std::string label = "i:";
        if (at > i) {
          label += s[i];
          label += v;
        } else {
          label += v;
          label += s[i];
        }
        add(std::move(romaji), StrayRomajiEdit::kInsertVowel, 1.0f,
            std::move(label));
      }
    }
  }
  // An extra key.
  for (const size_t i : positions) {
    std::string romaji = s;
    romaji.erase(i, 1);
    add(std::move(romaji), StrayRomajiEdit::kDelete, 1.5f,
        std::string("d:") + s[i]);
  }
  // A comma or period next to the letter.
  for (const size_t i : positions) {
    for (const char p : PunctuationNeighbors(s[i])) {
      std::string romaji = s;
      romaji[i] = p;
      add(std::move(romaji), StrayRomajiEdit::kPunctuation, 1.0f,
          std::string("s:") + p + s[i]);
    }
  }
  // A neighbor key.
  for (const size_t i : positions) {
    for (const char n : QwertyNeighbors(s[i])) {
      std::string romaji = s;
      romaji[i] = n;
      add(std::move(romaji), StrayRomajiEdit::kSubstitute, 1.5f,
          std::string("s:") + n + s[i]);
    }
  }
  // Two keys swapped.
  for (const size_t i : positions) {
    if (i > 0 && s[i - 1] != s[i]) {
      std::string romaji = s;
      std::swap(romaji[i - 1], romaji[i]);
      add(std::move(romaji), StrayRomajiEdit::kTranspose, 1.5f,
          std::string("t:") + s[i - 1] + s[i]);
    }
    if (i + 1 < s.size() && s[i] != s[i + 1]) {
      std::string romaji = s;
      std::swap(romaji[i], romaji[i + 1]);
      add(std::move(romaji), StrayRomajiEdit::kTranspose, 1.5f,
          std::string("t:") + s[i] + s[i + 1]);
    }
  }
  return edits;
}

}  // namespace engine
}  // namespace mozc
