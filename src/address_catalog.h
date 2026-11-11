#ifndef BLSE_ADDRESS_CATALOG_H
#define BLSE_ADDRESS_CATALOG_H
#include "address_resolver.h"
namespace blse {
struct CatalogRecord {
    const char* profile;
    const char* module;
    AddressRecord address;
};
// Caller supplies an independently identified exact build profile and a readable span
// for the named module; a successful byte match does not establish function semantics.
ResolveResult resolve_catalog(const std::uint8_t* module_data, std::size_t module_size,
    const CatalogRecord* records, std::size_t count, const char* profile,
    const char* module, std::uint32_t id);
}
#endif
