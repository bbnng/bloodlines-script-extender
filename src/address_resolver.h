#ifndef BLSE_ADDRESS_RESOLVER_H
#define BLSE_ADDRESS_RESOLVER_H
#include <cstddef>
#include <cstdint>
#include "signature.h"
namespace blse {
// The caller selects a verified build profile and supplies an owned, readable module span.
// IDs and offsets are build-specific data, not a promise of cross-build ABI compatibility.
struct AddressRecord {
    std::uint32_t id;
    std::size_t offset;
    const std::uint8_t* expected;
    const std::uint8_t* mask;
    std::size_t length;
};
enum class ResolveStatus { resolved, unknown_id, invalid_record, out_of_bounds, bytes_mismatch, duplicate_id };
struct ResolveResult { ResolveStatus status; std::size_t offset; };
ResolveResult resolve_offset(const std::uint8_t* module, std::size_t size,
                             const AddressRecord* records, std::size_t count, std::uint32_t id);
}
#endif
