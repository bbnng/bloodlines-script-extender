#ifndef BLSE_HOST_INFO_H
#define BLSE_HOST_INFO_H
namespace blse {
constexpr const char* runtime_version = "0.6.2";
struct HostInfo {
    const char* version;       // runtime_version
    const char* build_profile; // recognized profile ID or nullptr
};
}
#endif
