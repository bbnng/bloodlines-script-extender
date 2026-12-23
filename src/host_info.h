#ifndef BLSE_HOST_INFO_H
#define BLSE_HOST_INFO_H
namespace blse {
constexpr const char* runtime_version = "0.8.2";
struct HostInfo {
    const char* version;       // runtime_version
    const char* build_profile; // recognized profile ID or nullptr
    // With a profile: "" when the DLLs are files BLSE knows, otherwise the DLLs a patch edited in
    // place, comma-separated ("vampire.dll"). nullptr without a profile.
    const char* build_edited = nullptr;
};
}
#endif
