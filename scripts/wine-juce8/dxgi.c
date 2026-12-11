/* dxgi.dll shim for JUCE 8 plug-ins under Wine. Everything is forwarded to Wine's own dxgi
   (a copy loaded as wdxgi.dll), with two gaps filled in:
   - IDXGIOutput::WaitForVBlank (Wine: E_NOTIMPL). JUCE 8 paints on that wait.
   - IDXGIFactory2::CreateSwapChainForComposition (Wine: stub). JUCE later attaches that swap
     chain to its window through DirectComposition; bind it to that window right away instead.
     The window is the visible one of this thread whose client area has the requested size. */
#define COBJMACROS
#include <windows.h>
#include <dxgi1_2.h>

typedef HRESULT (WINAPI *create_factory_fn)(REFIID, void **);
typedef HRESULT (WINAPI *create_factory2_fn)(UINT, REFIID, void **);
typedef HRESULT (STDMETHODCALLTYPE *for_hwnd_fn)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);
static HMODULE real;
static LONG patched;

static FARPROC sym(const char *name)
{
    if (!real) real = LoadLibraryA("wdxgi.dll");
    return real ? GetProcAddress(real, name) : NULL;
}

static HRESULT STDMETHODCALLTYPE wait_for_vblank(IDXGIOutput *iface)
{
    static LARGE_INTEGER frequency;
    LARGE_INTEGER now;
    LONGLONG period, next;
    (void)iface;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    period = frequency.QuadPart / 60;
    next = (now.QuadPart / period + 1) * period;
    Sleep((DWORD)((next - now.QuadPart) * 1000 / frequency.QuadPart) + 1);
    return S_OK;
}

struct match { UINT width, height; HWND found; };

static BOOL CALLBACK match_window(HWND hwnd, LPARAM param)
{
    struct match *m = (struct match *)param;
    RECT r;
    if (!m->found && IsWindowVisible(hwnd) && GetClientRect(hwnd, &r)
            && (UINT)(r.right - r.left) == m->width && (UINT)(r.bottom - r.top) == m->height)
        m->found = hwnd;
    if (!m->found) EnumChildWindows(hwnd, match_window, param);
    return !m->found;
}

static HRESULT STDMETHODCALLTYPE for_composition(IDXGIFactory2 *factory, IUnknown *device,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output, IDXGISwapChain1 **out)
{
    struct match m;
    DXGI_SWAP_CHAIN_DESC1 copy = *desc;
    m.width = desc->Width; m.height = desc->Height; m.found = NULL;
    EnumThreadWindows(GetCurrentThreadId(), match_window, (LPARAM)&m);
    if (!m.found) return DXGI_ERROR_INVALID_CALL;
    copy.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    return ((for_hwnd_fn)factory->lpVtbl->CreateSwapChainForHwnd)(factory, device, m.found, &copy, NULL, output, out);
}

static void patch(void **slot, void *function)
{
    DWORD old;
    if (*slot != function && VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
    {
        *slot = function;
        VirtualProtect(slot, sizeof(*slot), old, &old);
    }
}

/* Wine's objects share one vtable per interface, so patching one instance covers all. */
static void patch_vtables(IUnknown *object)
{
    IDXGIFactory1 *factory;
    IDXGIFactory2 *f2;
    IDXGIAdapter1 *adapter;
    IDXGIOutput *output;
    UINT a, o;
    if (InterlockedExchange(&patched, 1)) return;
    if (FAILED(IUnknown_QueryInterface(object, &IID_IDXGIFactory1, (void **)&factory))) return;
    if (SUCCEEDED(IDXGIFactory1_QueryInterface(factory, &IID_IDXGIFactory2, (void **)&f2)))
    {
        patch((void **)&f2->lpVtbl->CreateSwapChainForComposition, (void *)for_composition);
        IDXGIFactory2_Release(f2);
    }
    for (a = 0; IDXGIFactory1_EnumAdapters1(factory, a, &adapter) == S_OK; ++a)
    {
        for (o = 0; IDXGIAdapter1_EnumOutputs(adapter, o, &output) == S_OK; ++o)
        {
            patch((void **)&output->lpVtbl->WaitForVBlank, (void *)wait_for_vblank);
            IDXGIOutput_Release(output);
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
}

static HRESULT create(const char *name, REFIID iid, void **out)
{
    create_factory_fn fn = (create_factory_fn)sym(name);
    HRESULT hr;
    if (!fn) return E_FAIL;
    hr = fn(iid, out);
    if (SUCCEEDED(hr)) patch_vtables((IUnknown *)*out);
    return hr;
}

HRESULT WINAPI CreateDXGIFactory(REFIID iid, void **out) { return create("CreateDXGIFactory", iid, out); }
HRESULT WINAPI CreateDXGIFactory1(REFIID iid, void **out) { return create("CreateDXGIFactory1", iid, out); }
HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID iid, void **out)
{
    create_factory2_fn fn = (create_factory2_fn)sym("CreateDXGIFactory2");
    HRESULT hr;
    if (!fn) return E_FAIL;
    hr = fn(flags, iid, out);
    if (SUCCEEDED(hr)) patch_vtables((IUnknown *)*out);
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}
