#include "research_profile.h"
namespace blse {
namespace {
// Initial bytes seen at engine.dll preferred VA 0x200da9a0, RVA 0x000da9a0.
const std::uint8_t python_init_prefix[] = {0x81,0xec,0x20,0x01,0x00,0x00,0x53,0x56,0x57,0x33,0xc0};
const std::uint8_t exact[] = {255,255,255,255,255,255,255,255,255,255,255};
}
const CatalogRecord research_addresses[] = {
    {"vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd", "engine.dll",
     {python_initialization_entry,0x000da9a0,python_init_prefix,exact,sizeof(python_init_prefix)}}
};
const std::size_t research_address_count = sizeof(research_addresses) / sizeof(research_addresses[0]);
}
