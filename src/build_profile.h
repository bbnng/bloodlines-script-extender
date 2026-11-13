#ifndef BLSE_BUILD_PROFILE_H
#define BLSE_BUILD_PROFILE_H
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace blse {
using Sha256 = std::array<std::uint8_t, 32>;

// SHA-256 of a whole file. Returns false if it cannot be read. With `head`, also keeps the file's
// first `head_size` bytes (fewer if the file is shorter), for read_pe_layout.
bool sha256_file(const std::wstring& path, Sha256& out);
bool sha256_file(const std::wstring& path, Sha256& out, std::vector<std::uint8_t>* head, std::size_t head_size);
bool sha256_bytes(const void* data, std::size_t size, Sha256& out);
std::string to_hex(const Sha256& hash);

// The four binaries that together determine engine addresses.
enum ProfileModule { module_exe, module_engine, module_python, module_vampire, module_count };

// What the linker wrote into a DLL's PE headers: its link time and its sections. A patch that edits
// a DLL in place (the Unofficial Patch changes bytes in the game's DLLs and never rebuilds them)
// keeps all of it, so the layout tells "the same build, edited" apart from a different build.
struct PeSection {
    char name[8];
    std::uint32_t address, size, raw_offset, raw_size; // VirtualAddress, VirtualSize, PointerToRawData, SizeOfRawData
};
constexpr std::size_t max_pe_sections = 8;
struct PeLayout {
    std::uint32_t timestamp = 0; // 0: none (unknown or unreadable)
    std::uint32_t count = 0;
    PeSection sections[max_pe_sections] = {};
};
// Reads the layout from the start of a PE file (its headers; 4 KB is enough). False if it is not
// a 32-bit x86 PE file or has more sections than kept.
bool read_pe_layout(const std::uint8_t* data, std::size_t size, PeLayout& out);
// True if `actual` is `analyzed` edited in place: the same link time and exactly the same sections.
// Strict on purpose: the retail 1.2 vampire.dll has the analyzed build's link time too, but it is
// encrypted on disk by its copy protection, which adds two sections and grows two others.
bool same_build_layout(const PeLayout& analyzed, const PeLayout& actual);

// The analyzed file's blocks: the first four bytes (little-endian) of the SHA-256 of each
// build_block_size block (the last one may be shorter). tools\Get-BuildBlocks.ps1 writes them.
constexpr std::size_t build_block_size = 4096;
struct BlockTable {
    const std::uint32_t* hashes;
    std::size_t count;
};
// The same hashes for a file on disk. False if it cannot be read.
bool block_hashes_file(const std::wstring& path, std::vector<std::uint32_t>& out);
// The indexes of the blocks that differ; a block only one of them has differs.
std::vector<std::size_t> changed_blocks(const BlockTable& analyzed, const std::vector<std::uint32_t>& actual);
// An edit in place is accepted only while it is small: at most a tenth of the file's blocks.
// (Unofficial Patch 12.0 changed 2 of vampire.dll's 1920.) A file that differs more is treated as
// another build, however its headers look.
bool small_edit(std::size_t changed, std::size_t total);
// The changed blocks as address ranges for the log, merged: ".text 0x1f4000-0x1f4fff, .data
// 0x571000-0x571fff" (addresses relative to the DLL's base; "file 0x..." outside any section).
// At most `max_ranges`, then ", ...".
std::string describe_blocks(const PeLayout& layout, const std::vector<std::size_t>& changed, std::size_t max_ranges);

struct BuildProfile {
    const char* id;
    Sha256 hashes[module_count];
    PeLayout layouts[module_count];  // Vampire.exe's is unused
    BlockTable blocks[module_count]; // the analyzed files' blocks; Vampire.exe's is unused
};

struct BuildMatch {
    const BuildProfile* profile = nullptr;
    bool edited[module_count] = {}; // true: the file differs, its layout is the analyzed build's
};

// Returns the matching profile, or none when the combination is not known. Vampire.exe is not
// compared: BLSE uses no code in the launcher, which differs between installs (Steam, the
// Unofficial Patch's Advanced EXE). A DLL matches by its hash, or (0.6.3) by its layout when a
// patch edited it in place, as each Unofficial Patch release does; the caller then checks that the
// edit is small (changed_blocks, small_edit). An exact match of all three DLLs is preferred.
// What a layout match means: the same compiled build, so its functions, globals and structure
// layouts are where BLSE expects them. It does not mean the code is unchanged. Features check the
// first bytes of the functions they hook or call, which catches a patch that replaced or redirected
// one; a change deeper inside a function, or to code that uses a structure BLSE reads, is not
// detected. Each edit is logged by its address range.
// An unknown build still gets the Python API and plugins; only address-dependent
// features require a known profile.
BuildMatch identify_build(const Sha256 (&hashes)[module_count], const PeLayout (&layouts)[module_count],
                          const BuildProfile* profiles, std::size_t count);
BuildMatch identify_build(const Sha256 (&hashes)[module_count], const PeLayout (&layouts)[module_count]);
}
#endif
