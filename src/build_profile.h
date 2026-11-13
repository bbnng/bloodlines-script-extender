#ifndef BLSE_BUILD_PROFILE_H
#define BLSE_BUILD_PROFILE_H
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
namespace blse {
using Sha256 = std::array<std::uint8_t, 32>;

// SHA-256 of a whole file. Returns false if it cannot be read.
bool sha256_file(const std::wstring& path, Sha256& out);
bool sha256_bytes(const void* data, std::size_t size, Sha256& out);
std::string to_hex(const Sha256& hash);

// The four binaries that together determine engine addresses.
enum ProfileModule { module_exe, module_engine, module_python, module_vampire, module_count };

struct BuildProfile {
    const char* id;
    Sha256 hashes[module_count];
};

// Returns the matching profile, or nullptr when the combination is not known. Vampire.exe's hash is
// not compared: BLSE uses no code in the launcher, which differs between installs (Steam, the
// Unofficial Patch's Advanced EXE).
// An unknown build still gets the Python API and plugins; only address-dependent
// features require a known profile.
const BuildProfile* identify_build(const Sha256 (&hashes)[module_count],
                                   const BuildProfile* profiles, std::size_t count);
const BuildProfile* identify_build(const Sha256 (&hashes)[module_count]);
}
#endif
