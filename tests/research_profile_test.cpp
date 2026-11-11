#include "research_profile.h"
#include <vector>
#include <cstdio>
int main() {
    const auto& row = blse::research_addresses[0];
    if (blse::research_address_count != 1 || row.address.id != blse::python_initialization_entry) return 1;
    std::vector<std::uint8_t> data(row.address.offset + row.address.length, 0);
    for (std::size_t i=0; i<row.address.length; ++i) data[row.address.offset+i] = row.address.expected[i];
    auto a=blse::resolve_catalog(data.data(),data.size(),blse::research_addresses,blse::research_address_count,row.profile,row.module,row.address.id);
    if (a.status != blse::ResolveStatus::resolved || a.offset != 0xda9a0) return 2;
    data[row.address.offset] ^= 1;
    if (blse::resolve_catalog(data.data(),data.size(),blse::research_addresses,blse::research_address_count,row.profile,row.module,row.address.id).status != blse::ResolveStatus::bytes_mismatch) return 3;
    puts("Research profile tests passed"); return 0;
}
