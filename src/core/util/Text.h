#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace maxdaw::text {

// Levenshtein distance (case-insensitive).
std::size_t editDistance(std::string_view a, std::string_view b);

// Up to `maxResults` candidates that look like a typo of `word`, best first.
// Also matches candidates that contain `word` or share its dotted prefix.
std::vector<std::string> closestMatches(std::string_view word,
                                        const std::vector<std::string>& candidates,
                                        std::size_t maxResults = 3);

// "Did you mean 'a' or 'b'?" or "" when nothing is close.
std::string didYouMean(std::string_view word, const std::vector<std::string>& candidates);

std::string join(const std::vector<std::string>& parts, std::string_view separator);
std::string toLower(std::string_view s);

// Shortest decimal text that round-trips: 4 -> "4", 0.5 -> "0.5", -6.25 -> "-6.25".
// Non-finite values print as "0" (they are never valid in a project).
std::string formatNumber(double value);

// Same, rounded to at most `decimals` fraction digits with trailing zeros removed.
std::string formatNumber(double value, int decimals);

}  // namespace maxdaw::text
