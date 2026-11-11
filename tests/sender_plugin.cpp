#include "blse_api.h"
#include <windows.h>
struct Worker { const BLSE_HostAPI* host; int result; };
static DWORD WINAPI wrong_thread(void* value) {
    auto* worker = static_cast<Worker*>(value);
    worker->result = worker->host->publish(worker->host->context, "test.message", "abc", 3);
    return 0;
}
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* host) {
    if (!host || host->struct_size < sizeof(BLSE_HostAPI) || !host->publish) return 0;
    Worker worker = {host,-1};
    HANDLE thread = CreateThread(nullptr, 0, wrong_thread, &worker, 0, nullptr);
    if (!thread) return 0;
    WaitForSingleObject(thread, INFINITE); CloseHandle(thread);
    if (worker.result != 0) return 0;
    return host->publish(host->context, "test.message", "abc", 3);
}
