#ifndef BLSE_SIGNATURE_H
#define BLSE_SIGNATURE_H
#include <cstddef>
#include <cstdint>
namespace blse {
enum class MatchStatus { unique, not_found, ambiguous, invalid };
struct Match { MatchStatus status; std::size_t offset; };
// Search a caller-verified, readable span. Mask bytes must be 0 (wildcard) or 0xff (exact).
// Empty and entirely wildcard patterns are rejected. The caller must verify semantics.
Match find_unique(const std::uint8_t* data, std::size_t data_size,
                  const std::uint8_t* pattern, const std::uint8_t* mask, std::size_t length);
}
#endif
