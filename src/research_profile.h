#ifndef BLSE_RESEARCH_PROFILE_H
#define BLSE_RESEARCH_PROFILE_H
#include "address_catalog.h"
namespace blse {
// Research-only entry, not part of the public plugin ABI and not used to patch code.
constexpr std::uint32_t python_initialization_entry = 0x1001;
extern const CatalogRecord research_addresses[];
extern const std::size_t research_address_count;
}
#endif
