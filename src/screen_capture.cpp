// Screenshots from Direct3D 9 (0.8): the console command blse_screenshot [name] saves the next finished
// frame (the game, its interface, BLSE's overlay and the pointer) as blse\screenshots\<name>.png.
// Windows' own capture (PrintWindow) gives blank frames for the game, and the game's jpeg command saves
// nothing, so this is how a frame can be looked at outside the game.
#include "screen_capture.h"
#include "draw_callbacks.h"
#include <windows.h>
#include <d3d9.h>
#include <wincodec.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace blse {
namespace {

std::wstring pending_path;
std::wstring folder;
void (*log_fn)(const char*) = nullptr;

void logf(const char* fmt, const char* a, int b = 0, int c = 0) {
    if (!log_fn) return;
    char line[400];
    std::snprintf(line, sizeof(line), fmt, a, b, c);
    log_fn(line);
}

std::string narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? static_cast<std::size_t>(n - 1) : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

bool write_png(const std::wstring& path, int w, int h, const std::vector<BYTE>& bgra) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) {
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA; // the PNG encoder takes BGRA (alpha set to 255)
        ok = SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat32bppBGRA &&
             SUCCEEDED(frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w) * 4, static_cast<UINT>(bgra.size()),
                                          const_cast<BYTE*>(bgra.data()))) &&
             SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

// The back buffer's pixels (the finished frame), as 32-bit BGRA rows (alpha 255).
const char* read_frame(IDirect3DDevice9* dev, int& w, int& h, std::vector<BYTE>& out) {
    IDirect3DSurface9* rt = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &rt)) || !rt) return "no back buffer";
    D3DSURFACE_DESC d = {};
    rt->GetDesc(&d);
    if (d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8) { rt->Release(); return "the frame is not 32-bit RGB"; }
    IDirect3DSurface9* source = rt;
    IDirect3DSurface9* resolved = nullptr;
    if (d.MultiSampleType != D3DMULTISAMPLE_NONE) { // antialiasing: resolve into a plain render target first
        if (FAILED(dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &resolved, nullptr)) ||
            FAILED(dev->StretchRect(rt, nullptr, resolved, nullptr, D3DTEXF_NONE))) {
            if (resolved) resolved->Release();
            rt->Release();
            return "could not resolve the antialiased frame";
        }
        source = resolved;
    }
    IDirect3DSurface9* copy = nullptr;
    const char* why = nullptr;
    if (FAILED(dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr)) || !copy)
        why = "no memory for the copy";
    else if (FAILED(dev->GetRenderTargetData(source, copy)))
        why = "the frame could not be copied";
    else {
        D3DLOCKED_RECT lr = {};
        if (FAILED(copy->LockRect(&lr, nullptr, D3DLOCK_READONLY))) why = "the copy could not be read";
        else {
            w = static_cast<int>(d.Width);
            h = static_cast<int>(d.Height);
            out.resize(static_cast<std::size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y) {
                const BYTE* row = static_cast<const BYTE*>(lr.pBits) + static_cast<std::size_t>(y) * lr.Pitch;
                BYTE* dst = &out[static_cast<std::size_t>(y) * w * 4];
                std::memcpy(dst, row, static_cast<std::size_t>(w) * 4);
                for (int x = 0; x < w; ++x) dst[x * 4 + 3] = 0xFF;
            }
            copy->UnlockRect();
        }
    }
    if (copy) copy->Release();
    if (resolved) resolved->Release();
    rt->Release();
    return why;
}

// The frame is read in IDirect3DDevice9::Present (vtable slot 17), patched only while a screenshot
// waits: the game's interface may still be drawn after the surface's FinishDrawing (list rows were
// missing there), and Present gets the frame exactly as shown.
typedef HRESULT (STDMETHODCALLTYPE* PresentFn)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
constexpr int slot_present = 17;
void** patched_vtable = nullptr;
PresentFn original_present = nullptr;

bool write_slot(void** vtable, void* value) {
    __try {
        DWORD old = 0;
        if (!VirtualProtect(&vtable[slot_present], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
        vtable[slot_present] = value;
        VirtualProtect(&vtable[slot_present], sizeof(void*), old, &old);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void** read_device_vtable(IDirect3DDevice9* dev, PresentFn& out_present) {
    out_present = nullptr;
    __try {
        void** vt = *reinterpret_cast<void***>(dev);
        if (!vt) return nullptr;
        out_present = reinterpret_cast<PresentFn>(vt[slot_present]);
        return vt;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_present = nullptr;
        return nullptr;
    }
}

void save_now(IDirect3DDevice9* dev) {
    const std::wstring path = pending_path;
    pending_path.clear();
    int w = 0, h = 0;
    std::vector<BYTE> px;
    const char* why = read_frame(dev, w, h, px);
    if (why) { logf("screenshot: not saved (%s)", why); return; }
    CreateDirectoryW(folder.c_str(), nullptr);
    if (!write_png(path, w, h, px)) { logf("screenshot: %s could not be written", narrow(path).c_str()); return; }
    logf("screenshot: saved %s (%dx%d)", narrow(path).c_str(), w, h);
}

HRESULT STDMETHODCALLTYPE hook_present(IDirect3DDevice9* dev, const RECT* a, const RECT* b, HWND c, const RGNDATA* d) {
    const PresentFn original = original_present;
    if (patched_vtable) { write_slot(patched_vtable, reinterpret_cast<void*>(original)); patched_vtable = nullptr; }
    if (!pending_path.empty()) { try { save_now(dev); } catch (...) {} }
    return original(dev, a, b, c, d);
}

} // namespace

void init_screen_capture(const std::wstring& blse_root, void (*log)(const char*)) {
    folder = blse_root + L"screenshots\\";
    log_fn = log;
}

bool request_screenshot(const char* name) {
    std::wstring file;
    if (name && *name) {
        for (const char* p = name; *p; ++p) {
            const char c = *p;
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            file.push_back(ok ? static_cast<wchar_t>(c) : L'_');
            if (file.size() >= 64) break;
        }
    } else {
        SYSTEMTIME t = {};
        GetLocalTime(&t);
        wchar_t stamp[40];
        swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u-%03u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        file = stamp;
    }
    if (folder.empty()) return false;
    pending_path = folder + file + L".png";
    return true;
}

void screen_capture_reset() {
    if (patched_vtable && original_present) {
        write_slot(patched_vtable, reinterpret_cast<void*>(original_present));
    }
    patched_vtable = nullptr;
    original_present = nullptr;
    pending_path.clear();
}

void screen_capture_frame_end() {
    if (pending_path.empty() || patched_vtable) return;
    auto* dev = static_cast<IDirect3DDevice9*>(d3d9_device());
    if (!dev) { pending_path.clear(); logf("screenshot: not saved (%s)", d3d9_unavailable_reason()); return; }
    PresentFn present = nullptr;
    void** vtable = read_device_vtable(dev, present);
    if (!vtable || !present) { pending_path.clear(); logf("screenshot: not saved (%s)", "unreadable device vtable"); return; }
    original_present = present;
    if (reinterpret_cast<void*>(original_present) == reinterpret_cast<void*>(&hook_present) || !write_slot(vtable, reinterpret_cast<void*>(&hook_present))) {
        save_now(dev); // could not wait for Present: the frame as it is now
        return;
    }
    patched_vtable = vtable;
}

} // namespace blse
