#pragma once

#include <cctype>
#include <optional>
#include <string_view>

namespace aim {

// How well query matches text, for the command palette: every character of the query must appear
// in order (case-insensitive). Higher is better. Matches at word starts and runs of consecutive
// characters score more, and shorter texts win ties. Empty when it doesn't match.
inline std::optional<int> FuzzyMatchScore(std::string_view query, std::string_view text) {
  if (query.empty()) {
    return 0;
  }
  auto lower = [](char c) { return (char)std::tolower((unsigned char)c); };
  auto is_word_start = [&](size_t i) {
    if (i == 0) {
      return true;
    }
    char prev = text[i - 1];
    char cur = text[i];
    return prev == ' ' || prev == '_' || prev == '-' || prev == '/' || prev == '(' ||
           (std::islower((unsigned char)prev) && std::isupper((unsigned char)cur)) ||
           (std::isalpha((unsigned char)prev) && std::isdigit((unsigned char)cur));
  };

  // A plain substring is the strongest match.
  int score = 0;
  {
    std::string_view::size_type best = std::string_view::npos;
    for (size_t i = 0; i + query.size() <= text.size(); ++i) {
      bool equal = true;
      for (size_t j = 0; j < query.size(); ++j) {
        if (lower(text[i + j]) != lower(query[j])) {
          equal = false;
          break;
        }
      }
      if (equal) {
        if (best == std::string_view::npos || (is_word_start(i) && !is_word_start(best))) {
          best = i;
        }
        if (is_word_start(i)) {
          break;
        }
      }
    }
    if (best != std::string_view::npos) {
      score = 1000 + (int)query.size() * 10 + (is_word_start(best) ? 300 : 0) +
              (best == 0 ? 200 : 0);
      return score - (int)text.size();
    }
  }

  size_t qi = 0;
  int run = 0;
  for (size_t i = 0; i < text.size() && qi < query.size(); ++i) {
    if (lower(text[i]) == lower(query[qi])) {
      score += 10;
      if (is_word_start(i)) {
        score += 25;
      }
      if (run > 0) {
        score += 15 * run;
      }
      ++run;
      ++qi;
    } else {
      run = 0;
    }
  }
  if (qi < query.size()) {
    return std::nullopt;
  }
  return score - (int)text.size();
}

}  // namespace aim
