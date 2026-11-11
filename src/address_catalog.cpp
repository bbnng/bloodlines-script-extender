#include "address_catalog.h"
#include <cstring>
namespace blse {
ResolveResult resolve_catalog(const std::uint8_t* data, std::size_t size,
    const CatalogRecord* records, std::size_t count, const char* profile,
    const char* module, std::uint32_t id) {
    if (!data || (!records && count) || !profile || !*profile || !module || !*module)
        return {ResolveStatus::invalid_record, 0};
    const AddressRecord* selected = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& entry = records[i];
        if (!entry.profile || !*entry.profile || !entry.module || !*entry.module)
            return {ResolveStatus::invalid_record, 0};
        if (entry.address.id == id && !std::strcmp(entry.profile, profile) && !std::strcmp(entry.module, module)) {
            if (selected) return {ResolveStatus::duplicate_id, 0};
            selected = &entry.address;
        }
    }
    if (!selected) return {ResolveStatus::unknown_id, 0};
    return resolve_offset(data, size, selected, 1, id);
}
}
