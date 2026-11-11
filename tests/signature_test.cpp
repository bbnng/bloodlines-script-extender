#include "signature.h"
#include <cstdio>
int main() {
    const std::uint8_t data[] = {1,2,3,1,2,4,7};
    const std::uint8_t p[] = {1,2,3}, exact[] = {255,255,255}, wildcard[] = {255,255,0}, all[] = {0,0,0}, invalid[] = {255,1,255};
    auto a = blse::find_unique(data,sizeof(data),p,exact,sizeof(p));
    if (a.status != blse::MatchStatus::unique || a.offset != 0) return 1;
    if (blse::find_unique(data,sizeof(data),p,wildcard,sizeof(p)).status != blse::MatchStatus::ambiguous) return 2;
    if (blse::find_unique(data,2,p,exact,sizeof(p)).status != blse::MatchStatus::not_found) return 3;
    if (blse::find_unique(data,sizeof(data),p,all,sizeof(p)).status != blse::MatchStatus::invalid) return 4;
    if (blse::find_unique(data,sizeof(data),p,invalid,sizeof(p)).status != blse::MatchStatus::invalid) return 5;
    if (blse::find_unique(nullptr,sizeof(data),p,exact,sizeof(p)).status != blse::MatchStatus::invalid) return 6;
    const std::uint8_t tail[] = {4,7}; const std::uint8_t mask[] = {255,255};
    auto b = blse::find_unique(data,sizeof(data),tail,mask,sizeof(tail));
    if (b.status != blse::MatchStatus::unique || b.offset != 5) return 7;
    puts("Signature scanner tests passed"); return 0;
}
