// Test fixture for main-thread tasks (b0.5.27): a worker thread queues three tasks; each publishes
// "task.ran" with its number and whether it ran on the thread that loaded the plugin. The third one
// then crashes (the plugin must be disabled, the game must go on). task_plugin_done() waits for the
// worker.
#include "blse_api.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
static const BLSE_HostAPI* host = nullptr;
static DWORD load_thread = 0;
static HANDLE worker = nullptr;
static int numbers[3] = {1, 2, 3};
static void BLSE_CALL task(void* user) {
    const int n = *static_cast<int*>(user);
    char text[32];
    sprintf_s(text, "%d %s", n, GetCurrentThreadId() == load_thread ? "main" : "other");
    host->publish(host->context, "task.ran", text, std::strlen(text));
    if (n == 3) { volatile int* p = nullptr; *p = 1; }
}
static DWORD WINAPI work(void*) {
    for (int& n : numbers) host->add_task(host->context, task, &n);
    return 0;
}
extern "C" BLSE_EXPORT int BLSE_CALL BLSE_PluginLoad(const BLSE_HostAPI* h) {
    if (!h || !BLSE_HOST_HAS(h, add_task)) return 0;
    host = h;
    load_thread = GetCurrentThreadId();
    worker = CreateThread(nullptr, 0, work, nullptr, 0, nullptr);
    return worker ? 1 : 0;
}
extern "C" BLSE_EXPORT int task_plugin_done() {
    if (!worker) return 0;
    WaitForSingleObject(worker, 5000);
    // After being disabled, add_task refuses.
    return host->add_task(host->context, task, &numbers[0]);
}
