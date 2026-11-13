#include "build_profile.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#pragma comment(lib, "bcrypt.lib")

namespace blse {
namespace {
class Hasher {
public:
    Hasher() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) { alg_ = nullptr; return; }
        if (BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) hash_ = nullptr;
    }
    ~Hasher() { if (hash_) BCryptDestroyHash(hash_); if (alg_) BCryptCloseAlgorithmProvider(alg_, 0); }
    Hasher(const Hasher&) = delete;
    Hasher& operator=(const Hasher&) = delete;
    bool ok() const { return hash_ != nullptr; }
    bool add(const void* data, ULONG size) {
        return BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), size, 0) >= 0;
    }
    bool finish(Sha256& out) { return BCryptFinishHash(hash_, out.data(), static_cast<ULONG>(out.size()), 0) >= 0; }
private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

constexpr Sha256 h(const char (&hex)[65]) {
    Sha256 out{};
    for (std::size_t i = 0; i < 32; ++i) {
        auto nibble = [](char c) -> std::uint8_t {
            return static_cast<std::uint8_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        };
        out[i] = static_cast<std::uint8_t>(nibble(hex[2 * i]) << 4 | nibble(hex[2 * i + 1]));
    }
    return out;
}

constexpr PeSection s(const char (&name)[7], std::uint32_t address, std::uint32_t size, std::uint32_t raw_offset, std::uint32_t raw_size) {
    return {{name[0], name[1], name[2], name[3], name[4], name[5], 0, 0}, address, size, raw_offset, raw_size};
}

#include "build_blocks.inc"

const char analyzed_id[] = "vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd";
constexpr Sha256 exe_hash = h("80d73e7454241b64c494ded4782b0a5f9d6e2da06856c95dbd1f7a78bc36eaf9");
constexpr Sha256 engine_hash = h("9d00b2c1e5edbad052fb0b514634ba54574666e12d1b408c46ce141d51ed2313");
constexpr Sha256 python_hash = h("2ce854ddd5191721f38ccbe6c19988655632c5c9a79fdfef03a4cd8f49b04645");
constexpr PeLayout engine_layout = {0x41afaf48, 5, {s(".text\0", 0x1000, 0x171fab, 0x1000, 0x172000), s(".rdata", 0x173000, 0x22dc2, 0x173000, 0x23000),
                                                    s(".data\0", 0x196000, 0x11faf78, 0x196000, 0x25000), s(".rsrc\0", 0x1391000, 0x3e60, 0x1bb000, 0x4000),
                                                    s(".reloc", 0x1395000, 0x25790, 0x1bf000, 0x26000)}};
constexpr PeLayout python_layout = {0x4164cbcc, 5, {s(".text\0", 0x1000, 0x6f2a2, 0x1000, 0x70000), s(".rdata", 0x71000, 0x6106, 0x71000, 0x7000),
                                                    s(".data\0", 0x78000, 0x2c340, 0x78000, 0x2b000), s(".rsrc\0", 0xa5000, 0x478, 0xa3000, 0x1000),
                                                    s(".reloc", 0xa6000, 0x70e6, 0xa4000, 0x8000)}};
constexpr PeLayout vampire_layout = {0x41afafae, 5, {s(".text\0", 0x1000, 0x443ea7, 0x1000, 0x444000), s(".rdata", 0x445000, 0xedd12, 0x445000, 0xee000),
                                                     s(".data\0", 0x533000, 0x4bfa78, 0x533000, 0x186000), s(".idata", 0x9f3000, 0x184f, 0x6b9000, 0x2000),
                                                     s(".reloc", 0x9f5000, 0xc3c5b, 0x6bb000, 0xc4000)}};
constexpr BlockTable engine_blocks = {blocks_engine, _countof(blocks_engine)};
constexpr BlockTable python_blocks = {blocks_python, _countof(blocks_python)};
constexpr BlockTable vampire_blocks = {blocks_vampire, _countof(blocks_vampire)};

// Order: Vampire.exe, engine.dll, vampire_python21.dll, vampire.dll.
const BuildProfile known_profiles[] = {
    {analyzed_id, // Unofficial Patch + Advanced EXE loader
     {exe_hash, engine_hash, python_hash, h("c546f4de2003624d72f54d03805e0dbe1d8157231adcc62368ff53fe6e48a76f")},
     {{}, engine_layout, python_layout, vampire_layout},
     {{}, engine_blocks, python_blocks, vampire_blocks}},
    // Unofficial Patch 12.0 (2026-11-12): the same vampire.dll with 10 bytes changed, a jump at
    // 0x1f463c and the file name "stats.txt" in .data at 0x571ee8 (now "nul"), neither used by BLSE.
    {analyzed_id,
     {exe_hash, engine_hash, python_hash, h("996e024577290cf0c91d74fcccd144089f1db2a1f8ef207844d1fa078939c3c8")},
     {{}, engine_layout, python_layout, vampire_layout},
     {{}, engine_blocks, python_blocks, vampire_blocks}},
};
}

bool sha256_bytes(const void* data, std::size_t size, Sha256& out) {
    Hasher hasher;
    return hasher.ok() && size <= 0xffffffffu && hasher.add(data, static_cast<ULONG>(size)) && hasher.finish(out);
}

bool sha256_file(const std::wstring& path, Sha256& out) { return sha256_file(path, out, nullptr, 0); }

bool sha256_file(const std::wstring& path, Sha256& out, std::vector<std::uint8_t>* head, std::size_t head_size) {
    if (head) head->clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    Hasher hasher;
    bool good = hasher.ok();
    std::vector<std::uint8_t> buffer(1 << 16);
    while (good) {
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) { good = false; break; }
        if (!got) break;
        if (head && head->size() < head_size)
            head->insert(head->end(), buffer.begin(), buffer.begin() + (std::min<std::size_t>)(got, head_size - head->size()));
        good = hasher.add(buffer.data(), got);
    }
    CloseHandle(file);
    return good && hasher.finish(out);
}

bool block_hashes_file(const std::wstring& path, std::vector<std::uint32_t>& out) {
    out.clear();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    bool good = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0;
    std::vector<std::uint8_t> block(build_block_size);
    while (good) {
        DWORD got = 0; // a block is read whole unless the file ends
        while (good && got < block.size()) {
            DWORD part = 0;
            if (!ReadFile(file, block.data() + got, static_cast<DWORD>(block.size() - got), &part, nullptr)) good = false;
            else if (!part) break;
            got += part;
        }
        if (!good || !got) break;
        BCRYPT_HASH_HANDLE hash = nullptr;
        std::uint8_t digest[32];
        good = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0 && BCryptHashData(hash, block.data(), got, 0) >= 0 &&
               BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
        if (hash) BCryptDestroyHash(hash);
        if (good) out.push_back(static_cast<std::uint32_t>(digest[0] | digest[1] << 8 | digest[2] << 16) | static_cast<std::uint32_t>(digest[3]) << 24);
    }
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    if (!good) out.clear();
    return good;
}

std::vector<std::size_t> changed_blocks(const BlockTable& analyzed, const std::vector<std::uint32_t>& actual) {
    std::vector<std::size_t> changed;
    const std::size_t count = (std::max)(analyzed.count, actual.size());
    for (std::size_t i = 0; i < count; ++i)
        if (i >= analyzed.count || i >= actual.size() || analyzed.hashes[i] != actual[i]) changed.push_back(i);
    return changed;
}

bool small_edit(std::size_t changed, std::size_t total) { return total > 0 && changed <= total / 10; }

std::string describe_blocks(const PeLayout& layout, const std::vector<std::size_t>& changed, std::size_t max_ranges) {
    struct Range { const PeSection* section; std::uint64_t first, last; };
    std::vector<Range> ranges;
    for (std::size_t index : changed) {
        const std::uint64_t offset = static_cast<std::uint64_t>(index) * build_block_size;
        const PeSection* in = nullptr;
        for (std::uint32_t i = 0; i < layout.count && i < max_pe_sections && !in; ++i) {
            const PeSection& sec = layout.sections[i];
            if (offset >= sec.raw_offset && offset < static_cast<std::uint64_t>(sec.raw_offset) + sec.raw_size) in = &sec;
        }
        // In a section: the address once loaded; elsewhere (headers, data after the sections): the file offset.
        const std::uint64_t first = in ? in->address + (offset - in->raw_offset) : offset;
        const std::uint64_t last = first + build_block_size - 1;
        if (!ranges.empty() && ranges.back().section == in && ranges.back().last + 1 == first) ranges.back().last = last;
        else ranges.push_back({in, first, last});
    }
    std::string text;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        if (i == max_ranges) { text += ", ..."; break; }
        char part[64];
        char name[9] = {};
        if (ranges[i].section) std::memcpy(name, ranges[i].section->name, 8);
        sprintf_s(part, "%s%s 0x%llx-0x%llx", i ? ", " : "", ranges[i].section ? name : "file",
                  static_cast<unsigned long long>(ranges[i].first), static_cast<unsigned long long>(ranges[i].last));
        text += part;
    }
    return text;
}

std::string to_hex(const Sha256& hash) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (auto b : hash) { s += digits[b >> 4]; s += digits[b & 15]; }
    return s;
}

namespace {
std::uint16_t u16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | p[1] << 8); }
std::uint32_t u32(const std::uint8_t* p) { return static_cast<std::uint32_t>(p[0] | p[1] << 8 | p[2] << 16) | static_cast<std::uint32_t>(p[3]) << 24; }
}

bool read_pe_layout(const std::uint8_t* data, std::size_t size, PeLayout& out) {
    out = PeLayout();
    if (!data || size < 0x40 || data[0] != 'M' || data[1] != 'Z') return false;
    const std::size_t pe = u32(data + 0x3c);
    if (pe > size || size - pe < 24 || std::memcmp(data + pe, "PE\0\0", 4) != 0 || u16(data + pe + 4) != 0x14c) return false;
    const std::size_t count = u16(data + pe + 6), optional = u16(data + pe + 20);
    const std::size_t table = pe + 24 + optional;
    if (count == 0 || count > max_pe_sections || table > size || (size - table) / 40 < count) return false;
    if (optional < 2 || u16(data + pe + 24) != 0x10b) return false; // PE32
    PeLayout layout;
    layout.timestamp = u32(data + pe + 8);
    layout.count = static_cast<std::uint32_t>(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint8_t* h = data + table + 40 * i;
        PeSection& sec = layout.sections[i];
        std::memcpy(sec.name, h, 8);
        sec.size = u32(h + 8);
        sec.address = u32(h + 12);
        sec.raw_size = u32(h + 16);
        sec.raw_offset = u32(h + 20);
    }
    if (!layout.timestamp) return false;
    out = layout;
    return true;
}

bool same_build_layout(const PeLayout& analyzed, const PeLayout& actual) {
    if (!analyzed.timestamp || analyzed.timestamp != actual.timestamp || !analyzed.count || actual.count != analyzed.count) return false;
    for (std::uint32_t i = 0; i < analyzed.count; ++i) {
        const PeSection& a = analyzed.sections[i];
        const PeSection& b = actual.sections[i];
        if (std::memcmp(a.name, b.name, 8) != 0 || a.address != b.address || a.size != b.size ||
            a.raw_offset != b.raw_offset || a.raw_size != b.raw_size) return false;
    }
    return true;
}

BuildMatch identify_build(const Sha256 (&hashes)[module_count], const PeLayout (&layouts)[module_count],
                          const BuildProfile* profiles, std::size_t count) {
    // Vampire.exe is not compared (0.6.1): BLSE uses no code in it, and the launcher differs between
    // installs of the same game (the Unofficial Patch's Advanced EXE, Steam's own Vampire.exe). Its
    // hash is still logged. Every address BLSE uses is in the three DLLs.
    for (int pass = 0; pass < 2; ++pass) { // first every DLL exact, then by layout
        for (std::size_t i = 0; i < count; ++i) {
            BuildMatch match;
            bool all = true;
            for (int m = 0; m < module_count && all; ++m) {
                if (m == module_exe || profiles[i].hashes[m] == hashes[m]) continue;
                all = pass == 1 && same_build_layout(profiles[i].layouts[m], layouts[m]);
                match.edited[m] = all;
            }
            if (!all) continue;
            match.profile = &profiles[i];
            return match;
        }
    }
    return BuildMatch();
}

BuildMatch identify_build(const Sha256 (&hashes)[module_count], const PeLayout (&layouts)[module_count]) {
    return identify_build(hashes, layouts, known_profiles, _countof(known_profiles));
}
}
