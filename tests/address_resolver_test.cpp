#include "address_resolver.h"
#include <cstdio>
int main() {
    const std::uint8_t data[] = {0x90,0x55,0x8b,0xec,0x90};
    const std::uint8_t pattern[] = {0x55,0x8b,0xec};
    const std::uint8_t mask[] = {255,255,255};
    blse::AddressRecord records[] = {{7,1,pattern,mask,3}};
    auto a = blse::resolve_offset(data,sizeof(data),records,1,7);
    if (a.status != blse::ResolveStatus::resolved || a.offset != 1) return 1;
    if (blse::resolve_offset(data,sizeof(data),records,1,8).status != blse::ResolveStatus::unknown_id) return 2;
    records[0].offset = 2;
    if (blse::resolve_offset(data,sizeof(data),records,1,7).status != blse::ResolveStatus::bytes_mismatch) return 3;
    records[0].offset = static_cast<std::size_t>(-1);
    if (blse::resolve_offset(data,sizeof(data),records,1,7).status != blse::ResolveStatus::out_of_bounds) return 4;
    records[0].offset = 1;
    blse::AddressRecord duplicates[] = {records[0],records[0]};
    if (blse::resolve_offset(data,sizeof(data),duplicates,2,7).status != blse::ResolveStatus::duplicate_id) return 5;
    const std::uint8_t wild[] = {0,0,0}; records[0].mask = wild;
    if (blse::resolve_offset(data,sizeof(data),records,1,7).status != blse::ResolveStatus::invalid_record) return 6;
    const std::uint8_t partial[] = {255,0,255}; records[0].mask = partial;
    if (blse::resolve_offset(data,sizeof(data),records,1,7).status != blse::ResolveStatus::resolved) return 7;
    if (blse::resolve_offset(nullptr,sizeof(data),records,1,7).status != blse::ResolveStatus::invalid_record) return 8;
    puts("Address resolver tests passed"); return 0;
}
