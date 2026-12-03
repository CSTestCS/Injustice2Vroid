// Installs the Direct3D 11 hooks by patching the shared vtables of the swap
// chain and immediate context classes (no code patching, so it coexists with
// overlays such as Steam's that detour the same functions).
#include <windows.h>

#include <atomic>
#include <d3d11.h>
#include <dxgi.h>

#include "Mod.h"
#include "Util.h"

namespace i2v {

namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ClearDepthFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);

PresentFn g_present = nullptr;
ResizeFn g_resize = nullptr;
ClearDepthFn g_clearDepth = nullptr;
void** g_swapVtbl = nullptr;
void** g_ctxVtbl = nullptr;
// Re-entrancy guard (the mod's own rendering must not re-enter the hook). Thread id
// instead of thread_local: no TLS machinery in a DLL loaded during process start-up.
std::atomic<DWORD> g_hookThread{0};

constexpr int kPresent = 8, kResizeBuffers = 13, kClearDepthStencilView = 53;

HRESULT STDMETHODCALLTYPE hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (g_hookThread.load() != GetCurrentThreadId() && !(flags & DXGI_PRESENT_TEST)) {
        g_hookThread = GetCurrentThreadId();
        Mod::get().onPresent(sc);
        g_hookThread = 0;
    }
    return g_present(sc, sync, flags);
}

HRESULT STDMETHODCALLTYPE hkResize(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    Mod::get().onResizeBuffers();
    return g_resize(sc, n, w, h, f, fl);
}

void STDMETHODCALLTYPE hkClearDepth(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT flags, FLOAT depth, UINT8 stencil) {
    if (g_hookThread.load() != GetCurrentThreadId()) Mod::get().onClearDepth(ctx, dsv, flags, depth);
    g_clearDepth(ctx, dsv, flags, depth, stencil);
}

bool patch(void** vtbl, int index, void* fn, void** original) {
    DWORD old;
    if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    *original = vtbl[index];
    vtbl[index] = fn;
    VirtualProtect(&vtbl[index], sizeof(void*), old, &old);
    return true;
}

void unpatch(void** vtbl, int index, void* original) {
    if (!vtbl || !original) return;
    DWORD old;
    if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return;
    vtbl[index] = original;
    VirtualProtect(&vtbl[index], sizeof(void*), old, &old);
}

}  // namespace

bool installHooks() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"I2VDummyWindow";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) { logf("hooks: cannot create dummy window"); return false; }

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.Width = 64;
    sd.BufferDesc.Height = 64;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* swap = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    // d3d11.dll is loaded at runtime: no load-time imports beyond core system DLLs.
    HMODULE d3d = LoadLibraryW(L"d3d11.dll");
    auto create = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(
                            reinterpret_cast<void*>(GetProcAddress(d3d, "D3D11CreateDeviceAndSwapChain")))
                      : nullptr;
    if (!create) {
        logf("hooks: d3d11.dll not available");
        DestroyWindow(hwnd);
        return false;
    }
    logf("hooks: creating a temporary Direct3D 11 device");
    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &swap, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &sd, &swap, &dev, &fl, &ctx);
    }
    if (FAILED(hr)) {
        logf("hooks: D3D11CreateDeviceAndSwapChain failed (0x%08lX)", hr);
        DestroyWindow(hwnd);
        return false;
    }
    g_swapVtbl = *reinterpret_cast<void***>(swap);
    g_ctxVtbl = *reinterpret_cast<void***>(ctx);
    bool ok = patch(g_swapVtbl, kPresent, reinterpret_cast<void*>(&hkPresent), reinterpret_cast<void**>(&g_present)) &&
              patch(g_swapVtbl, kResizeBuffers, reinterpret_cast<void*>(&hkResize), reinterpret_cast<void**>(&g_resize)) &&
              patch(g_ctxVtbl, kClearDepthStencilView, reinterpret_cast<void*>(&hkClearDepth), reinterpret_cast<void**>(&g_clearDepth));
    swap->Release();
    ctx->Release();
    dev->Release();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    logf(ok ? "hooks: Direct3D 11 hooks installed" : "hooks: failed to patch vtables");
    return ok;
}

void removeHooks() {
    unpatch(g_swapVtbl, kPresent, reinterpret_cast<void*>(g_present));
    unpatch(g_swapVtbl, kResizeBuffers, reinterpret_cast<void*>(g_resize));
    unpatch(g_ctxVtbl, kClearDepthStencilView, reinterpret_cast<void*>(g_clearDepth));
}

}  // namespace i2v
