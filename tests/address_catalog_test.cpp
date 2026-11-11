#include "address_catalog.h"
#include <cstdio>
int main() {
    const std::uint8_t module1[] = {0x90,0x55,0x8b,0xec};
    const std::uint8_t module2[] = {0x55,0x8b,0xec,0x90};
    const std::uint8_t bytes[] = {0x55,0x8b,0xec};
    const std::uint8_t mask[] = {255,255,255};
    blse::CatalogRecord rows[] = {{"build-a","engine",{42,1,bytes,mask,3}}, {"build-b","engine",{42,0,bytes,mask,3}}};
    auto a=blse::resolve_catalog(module1,sizeof(module1),rows,2,"build-a","engine",42);
    auto b=blse::resolve_catalog(module2,sizeof(module2),rows,2,"build-b","engine",42);
    if (a.status != blse::ResolveStatus::resolved || a.offset != 1 || b.status != blse::ResolveStatus::resolved || b.offset != 0) return 1;
    if (blse::resolve_catalog(module1,sizeof(module1),rows,2,"unknown","engine",42).status != blse::ResolveStatus::unknown_id) return 2;
    if (blse::resolve_catalog(module1,sizeof(module1),rows,2,"build-a","vampire",42).status != blse::ResolveStatus::unknown_id) return 3;
    if (blse::resolve_catalog(module2,sizeof(module2),rows,2,"build-a","engine",42).status != blse::ResolveStatus::bytes_mismatch) return 4;
    blse::CatalogRecord duplicate[] = {rows[0],rows[0]};
    if (blse::resolve_catalog(module1,sizeof(module1),duplicate,2,"build-a","engine",42).status != blse::ResolveStatus::duplicate_id) return 5;
    rows[1].module = nullptr;
    if (blse::resolve_catalog(module1,sizeof(module1),rows,2,"build-a","engine",42).status != blse::ResolveStatus::invalid_record) return 6;
    puts("Address catalog tests passed"); return 0;
}
