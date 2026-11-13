#include "build_profile.h"
#include <windows.h>
#include <bcrypt.h>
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

// Order: Vampire.exe, engine.dll, vampire_python21.dll, vampire.dll.
const BuildProfile known_profiles[] = {
    {"vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd", // Unofficial Patch + Advanced EXE loader
     {h("80d73e7454241b64c494ded4782b0a5f9d6e2da06856c95dbd1f7a78bc36eaf9"),
      h("9d00b2c1e5edbad052fb0b514634ba54574666e12d1b408c46ce141d51ed2313"),
      h("2ce854ddd5191721f38ccbe6c19988655632c5c9a79fdfef03a4cd8f49b04645"),
      h("c546f4de2003624d72f54d03805e0dbe1d8157231adcc62368ff53fe6e48a76f")}},
};
}

bool sha256_bytes(const void* data, std::size_t size, Sha256& out) {
    Hasher hasher;
    return hasher.ok() && size <= 0xffffffffu && hasher.add(data, static_cast<ULONG>(size)) && hasher.finish(out);
}

bool sha256_file(const std::wstring& path, Sha256& out) {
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
        good = hasher.add(buffer.data(), got);
    }
    CloseHandle(file);
    return good && hasher.finish(out);
}

std::string to_hex(const Sha256& hash) {
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(64);
    for (auto b : hash) { s += digits[b >> 4]; s += digits[b & 15]; }
    return s;
}

const BuildProfile* identify_build(const Sha256 (&hashes)[module_count], const BuildProfile* profiles, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        bool all = true;
        // Vampire.exe is not compared (0.6.1): BLSE uses no code in it, and the launcher differs between
        // installs of the same game (the Unofficial Patch's Advanced EXE, Steam's own Vampire.exe). Its
        // hash is still logged. Every address BLSE uses is in the three DLLs.
        for (int m = 0; m < module_count && all; ++m) all = m == module_exe || profiles[i].hashes[m] == hashes[m];
        if (all) return &profiles[i];
    }
    return nullptr;
}

const BuildProfile* identify_build(const Sha256 (&hashes)[module_count]) {
    return identify_build(hashes, known_profiles, _countof(known_profiles));
}
}
