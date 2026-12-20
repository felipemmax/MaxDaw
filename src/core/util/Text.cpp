#include "core/util/Text.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace maxdaw::text {

std::string toLower(std::string_view s) {
  std::string out(s);
  for (auto& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

std::size_t editDistance(std::string_view aIn, std::string_view bIn) {
  const std::string a = toLower(aIn);
  const std::string b = toLower(bIn);
  std::vector<std::size_t> prev(b.size() + 1), cur(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = j;
  for (std::size_t i = 1; i <= a.size(); ++i) {
    cur[0] = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t substitution = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, substitution});
    }
    std::swap(prev, cur);
  }
  return prev[b.size()];
}

std::vector<std::string> closestMatches(std::string_view word,
                                        const std::vector<std::string>& candidates,
                                        std::size_t maxResults) {
  if (word.empty()) return {};
  const std::string lowerWord = toLower(word);
  // `scored`: real typos. `loose`: only similar-looking; used when there is no typo match.
  std::vector<std::pair<std::size_t, std::string>> scored;
  std::vector<std::pair<std::size_t, std::string>> loose;
  for (const auto& candidate : candidates) {
    const std::string lowerCandidate = toLower(candidate);
    const std::size_t distance = editDistance(lowerWord, lowerCandidate);
    const std::size_t tolerance = std::max<std::size_t>(2, std::min(word.size(), candidate.size()) / 3);
    const bool contains = lowerWord.size() >= 3 && (lowerCandidate.find(lowerWord) != std::string::npos ||
                                                    lowerWord.find(lowerCandidate) != std::string::npos);
    // A shared beginning also counts ("volme" -> "volumeDb"), ranked after real typos.
    std::size_t commonPrefix = 0;
    while (commonPrefix < lowerWord.size() && commonPrefix < lowerCandidate.size() &&
           lowerWord[commonPrefix] == lowerCandidate[commonPrefix])
      ++commonPrefix;
    if (distance <= tolerance)
      scored.emplace_back(distance, candidate);
    else if (contains || commonPrefix >= 3)
      loose.emplace_back(distance, candidate);
  }
  if (scored.empty()) scored = std::move(loose);
  std::stable_sort(scored.begin(), scored.end(),
                   [](const auto& x, const auto& y) { return x.first < y.first; });
  std::vector<std::string> out;
  for (const auto& entry : scored) {
    if (out.size() >= maxResults) break;
    out.push_back(entry.second);
  }
  return out;
}

std::string didYouMean(std::string_view word, const std::vector<std::string>& candidates) {
  const auto matches = closestMatches(word, candidates);
  if (matches.empty()) return {};
  std::string out = "Did you mean ";
  for (std::size_t i = 0; i < matches.size(); ++i) {
    if (i > 0) out += (i + 1 == matches.size()) ? " or " : ", ";
    out += "'" + matches[i] + "'";
  }
  return out + "?";
}

std::string join(const std::vector<std::string>& parts, std::string_view separator) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += separator;
    out += parts[i];
  }
  return out;
}

std::string formatNumber(double value) {
  if (!std::isfinite(value)) return "0";
  if (value == 0.0) return "0";  // also folds -0
  if (value == std::floor(value) && std::fabs(value) < 9.0e15) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), static_cast<long long>(value));
    return std::string(buffer, result.ptr);
  }
  char buffer[64];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  return std::string(buffer, result.ptr);
}

std::string formatNumber(double value, int decimals) {
  if (!std::isfinite(value)) return "0";
  const double scale = std::pow(10.0, decimals);
  return formatNumber(std::round(value * scale) / scale);
}

}  // namespace maxdaw::text
