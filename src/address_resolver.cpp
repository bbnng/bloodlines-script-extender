#include "address_resolver.h"
namespace blse {
ResolveResult resolve_offset(const std::uint8_t* module, std::size_t size,
                             const AddressRecord* records, std::size_t count, std::uint32_t id) {
    if (!module || (!records && count)) return {ResolveStatus::invalid_record, 0};
    const AddressRecord* found = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        if (records[i].id == id) {
            if (found) return {ResolveStatus::duplicate_id, 0};
            found = &records[i];
        }
    }
    if (!found) return {ResolveStatus::unknown_id, 0};
    if (!found->expected || !found->mask || !found->length) return {ResolveStatus::invalid_record, 0};
    if (found->offset > size || found->length > size - found->offset) return {ResolveStatus::out_of_bounds, 0};
    bool has_exact = false;
    for (std::size_t i = 0; i < found->length; ++i) {
        if (found->mask[i] != 0 && found->mask[i] != 0xff) return {ResolveStatus::invalid_record, 0};
        if (found->mask[i]) has_exact = true;
    }
    if (!has_exact) return {ResolveStatus::invalid_record, 0};
    for (std::size_t i = 0; i < found->length; ++i)
        if (found->mask[i] && module[found->offset + i] != found->expected[i]) return {ResolveStatus::bytes_mismatch, 0};
    return {ResolveStatus::resolved, found->offset};
}
}

