#include "signature.h"
namespace blse {
Match find_unique(const std::uint8_t* data, std::size_t size, const std::uint8_t* pattern,
                  const std::uint8_t* mask, std::size_t length) {
    if (!data || !pattern || !mask || !length) return {MatchStatus::invalid, 0};
    bool has_exact = false;
    for (std::size_t j = 0; j < length; ++j) {
        if (mask[j] != 0 && mask[j] != 0xff) return {MatchStatus::invalid, 0};
        has_exact = has_exact || mask[j] == 0xff;
    }
    if (!has_exact) return {MatchStatus::invalid, 0};
    if (length > size) return {MatchStatus::not_found, 0};
    bool found = false; std::size_t offset = 0;
    for (std::size_t i = 0; i <= size - length; ++i) {
        std::size_t j = 0;
        for (; j < length; ++j) if (mask[j] && data[i+j] != pattern[j]) break;
        if (j == length) {
            if (found) return {MatchStatus::ambiguous, 0};
            found = true; offset = i;
        }
    }
    return found ? Match{MatchStatus::unique, offset} : Match{MatchStatus::not_found, 0};
}
}
