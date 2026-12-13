/* dxgi.dll shim for JUCE 8 plug-ins under Wine. Everything is forwarded to Wine's own dxgi
   (a copy loaded as wdxgi.dll), with two gaps filled in:
   - IDXGIOutput::WaitForVBlank (Wine: E_NOTIMPL). JUCE 8 paints on that wait.
   - IDXGIFactory2::CreateSwapChainForComposition (Wine: stub). JUCE later attaches that swap
     chain to its window through DirectComposition; bind it to that window right away instead.
     The window is the JUCE window of this thread whose client area has the requested size
     (else a visible one of that size). It also gets a few late repaints after it is shown,
     moved or resized: Wine loses what was presented while X was still placing the window,
     which left new dialogs (The Glue's authorisation) black. A window gets at most one
     swap chain (JUCE makes several menu windows of the same size: two swap chains on one
     window corrupted Wine's memory), freed again when JUCE releases the swap chain.
   - IDXGISwapChain1::Present1 with dirty rectangles (Wine ignores them). JUCE redraws only
     what changed and Windows copies the rest of the last frame into the next back buffer;
     Wine rotates the buffers without that copy, so the editor showed stale, white or
     flickering parts and knobs seemed not to move. Present1 here keeps a copy of the
     finished frame and puts it back into the new back buffer.
   - IDXGISwapChain2::GetFrameLatencyWaitableObject. JUCE paints only once that object is
     signalled; Wine's stopped being signalled after a few frames, so the editor froze on
     its first picture. Here it is a 60 Hz timer. */
#define COBJMACROS
#include <windows.h>
#include <dxgi1_3.h>
#include <d3d11.h>

typedef HRESULT (WINAPI *create_factory_fn)(REFIID, void **);
typedef HRESULT (WINAPI *create_factory2_fn)(UINT, REFIID, void **);
typedef HRESULT (STDMETHODCALLTYPE *for_hwnd_fn)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);
static HMODULE real;
static LONG patched;

static BOOL env_off(const char *name)   /* (for tests: NAME=0 turns a part off) */
{
    char value[4];
    return GetEnvironmentVariableA(name, value, sizeof(value)) && value[0] == '0';
}

static BOOL getenv_debug(void)
{
    return GetEnvironmentVariableA("COTOSTUDIO_JUCE8_DEBUG", NULL, 0) > 0;
}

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

/* The last finished frame of each swap chain (plug-ins have a few windows at most). */
struct saved_frame { IDXGISwapChain1 *chain; ID3D11Texture2D *copy; D3D11_TEXTURE2D_DESC desc; };
static struct saved_frame frames[16];
static CRITICAL_SECTION frames_lock;
typedef HRESULT (STDMETHODCALLTYPE *present1_fn)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
static present1_fn real_present1;

static HANDLE STDMETHODCALLTYPE latency_object(IDXGISwapChain2 *chain)
{
    /* Signalled 60 times a second, and each wait takes the signal (like the real one, once
       per frame). An object that stays signalled made JUCE's presenting thread of every
       window spin at full speed: with a menu open the message thread no longer got its
       turn and the plug-in, and the host with it, froze. JUCE closes it, which stops it. */
    HANDLE timer = env_off("COTOSTUDIO_JUCE8_PACE") ? NULL : CreateWaitableTimerA(NULL, FALSE, NULL);
    LARGE_INTEGER due;
    (void)chain;
    due.QuadPart = -10000;   /* in 1 ms, then every 16 ms */
    if (timer && !SetWaitableTimer(timer, &due, 16, NULL, NULL, FALSE))
    {
        CloseHandle(timer);
        timer = NULL;
    }
    return timer ? timer : CreateEventA(NULL, TRUE, TRUE, NULL);
}

static struct saved_frame *frame_of(IDXGISwapChain1 *chain)
{
    struct saved_frame *free_slot = NULL;
    UINT i;
    for (i = 0; i < ARRAYSIZE(frames); ++i)
    {
        if (frames[i].chain == chain) return &frames[i];
        if (!free_slot && !frames[i].chain) free_slot = &frames[i];
    }
    if (!free_slot)
    {
        /* Full: recycle the first one (a closed editor's). */
        free_slot = &frames[0];
        if (free_slot->copy) ID3D11Texture2D_Release(free_slot->copy);
        free_slot->copy = NULL;
    }
    free_slot->chain = chain;
    return free_slot;
}

static HRESULT STDMETHODCALLTYPE present1(IDXGISwapChain1 *chain, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS *params)
{
    ID3D11Texture2D *back = NULL;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    struct saved_frame *frame = NULL;
    HRESULT hr;
    static LONG presents;

    if (getenv_debug())
    {
        LONG n = InterlockedIncrement(&presents);
        if (n <= 4 || n % 60 == 0)
        {
            char line[64];
            wsprintfA(line, "COTO present %ld\n", n);
            OutputDebugStringA(line);
        }
    }

    /* JUCE destroys a menu's or dialog's window before its presenting thread stops. On
       Windows that swap chain belongs to no window; here it is bound to the window, and
       presenting into a destroyed one corrupted Wine's memory (the plug-in crashed after
       a right-click menu). Nothing is shown there any more anyway. */
    {
        HWND hwnd = NULL;
        if (SUCCEEDED(IDXGISwapChain1_GetHwnd(chain, &hwnd)) && hwnd && !IsWindow(hwnd))
            return S_OK;
    }

    if (env_off("COTOSTUDIO_JUCE8_KEEP")) return real_present1(chain, sync, flags, params);

    if ((flags & DXGI_PRESENT_TEST) || FAILED(IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back)))
        return real_present1(chain, sync, flags, params);

    ID3D11Texture2D_GetDevice(back, &device);
    ID3D11Device_GetImmediateContext(device, &context);
    EnterCriticalSection(&frames_lock);
    frame = frame_of(chain);
    {
        D3D11_TEXTURE2D_DESC desc;
        ID3D11Texture2D_GetDesc(back, &desc);   /* (fully written: no memset needed) */
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        if (!frame->copy || frame->desc.Width != desc.Width || frame->desc.Height != desc.Height || frame->desc.Format != desc.Format)
        {
            if (frame->copy) ID3D11Texture2D_Release(frame->copy);
            frame->copy = NULL;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &frame->copy))) frame->desc = desc;
        }
    }
    if (frame->copy) ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)frame->copy, (ID3D11Resource *)back);
    hr = real_present1(chain, sync, flags, params);
    if (SUCCEEDED(hr) && frame->copy) ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)back, (ID3D11Resource *)frame->copy);
    LeaveCriticalSection(&frames_lock);

    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    ID3D11Texture2D_Release(back);
    return hr;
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

struct match { UINT width, height; HWND found, juce; };

/* A JUCE peer is a window whose class name starts with "JUCE_".  The plug-in
   usually sits inside a host window of the very same size, so the size alone
   is not enough: drawing into the host window leaves the peer, which receives
   the mouse, out of step with what is on screen. */
static BOOL is_juce_window(HWND hwnd)
{
    char name[8];
    return GetClassNameA(hwnd, name, sizeof(name)) >= 5
        && name[0] == 'J' && name[1] == 'U' && name[2] == 'C' && name[3] == 'E' && name[4] == '_';
}

/* A window keeps this property while a swap chain is bound to it. JUCE makes several
   windows of the same size at once (menus start at 1x1): two swap chains bound to one
   window corrupted Wine's memory and the plug-in crashed. */
static const char bound_prop[] = "COTOSTUDIO.swapchain";

struct binding { IDXGISwapChain1 *chain; HWND hwnd; };
static struct binding bindings[64];
typedef ULONG (STDMETHODCALLTYPE *release_fn)(IDXGISwapChain1 *);
static release_fn real_release;

static ULONG STDMETHODCALLTYPE release_chain(IDXGISwapChain1 *chain)
{
    ULONG left = real_release(chain);
    UINT i;
    if (left) return left;
    EnterCriticalSection(&frames_lock);
    for (i = 0; i < ARRAYSIZE(bindings); ++i)
        if (bindings[i].chain == chain)
        {
            if (IsWindow(bindings[i].hwnd) && GetPropA(bindings[i].hwnd, bound_prop) == (HANDLE)chain)
                RemovePropA(bindings[i].hwnd, bound_prop);
            bindings[i].chain = NULL;
            bindings[i].hwnd = NULL;
        }
    for (i = 0; i < ARRAYSIZE(frames); ++i)
        if (frames[i].chain == chain)
        {
            if (frames[i].copy) ID3D11Texture2D_Release(frames[i].copy);
            frames[i].copy = NULL;
            frames[i].chain = NULL;
        }
    LeaveCriticalSection(&frames_lock);
    return 0;
}

static void bind_chain(IDXGISwapChain1 *chain, HWND hwnd)
{
    UINT i;
    SetPropA(hwnd, bound_prop, (HANDLE)chain);
    EnterCriticalSection(&frames_lock);
    for (i = 0; i < ARRAYSIZE(bindings); ++i)
        if (!bindings[i].chain || !IsWindow(bindings[i].hwnd))
        {
            bindings[i].chain = chain;
            bindings[i].hwnd = hwnd;
            break;
        }
    LeaveCriticalSection(&frames_lock);
}

static BOOL CALLBACK match_window(HWND hwnd, LPARAM param)
{
    struct match *m = (struct match *)param;
    RECT r;
    if (!m->juce && !GetPropA(hwnd, bound_prop) && GetClientRect(hwnd, &r)
            && (UINT)(r.right - r.left) == m->width && (UINT)(r.bottom - r.top) == m->height)
    {
        if (is_juce_window(hwnd)) m->juce = hwnd;
        else if (!m->found && IsWindowVisible(hwnd)) m->found = hwnd;
    }
    if (!m->juce) EnumChildWindows(hwnd, match_window, param);
    return !m->juce;
}

/* Wine drops what a swap chain presented while X was still mapping, moving or
   resizing the window, and JUCE only paints again when something changes, so a
   new dialog or menu could stay black.  The window is subclassed to ask for a
   few late repaints whenever it is shown, moved or resized. */
#define REFRESH_TIMER 0xC07015
static const char refresh_proc_prop[] = "COTOSTUDIO.refresh.proc";
static const char refresh_step_prop[] = "COTOSTUDIO.refresh.step";
static const UINT refresh_delays[] = { 100, 400, 1000 };

static LRESULT CALLBACK refresh_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC old = (WNDPROC)GetPropA(hwnd, refresh_proc_prop);
    if (msg == WM_TIMER && wp == REFRESH_TIMER)
    {
        UINT_PTR step = (UINT_PTR)GetPropA(hwnd, refresh_step_prop);
        KillTimer(hwnd, REFRESH_TIMER);
        InvalidateRect(hwnd, NULL, FALSE);
        if (++step < ARRAYSIZE(refresh_delays)) SetTimer(hwnd, REFRESH_TIMER, refresh_delays[step], NULL);
        SetPropA(hwnd, refresh_step_prop, (HANDLE)step);
        return 0;
    }
    if (msg == WM_SHOWWINDOW || msg == WM_WINDOWPOSCHANGED || msg == WM_SIZE)
    {
        SetPropA(hwnd, refresh_step_prop, (HANDLE)0);
        SetTimer(hwnd, REFRESH_TIMER, refresh_delays[0], NULL);
    }
    if (msg == WM_NCDESTROY)
    {
        KillTimer(hwnd, REFRESH_TIMER);
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)old);
        RemovePropA(hwnd, refresh_proc_prop);
        RemovePropA(hwnd, refresh_step_prop);
    }
    return old ? CallWindowProcW(old, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

static void keep_fresh(HWND hwnd)
{
    LONG_PTR old;
    char off[4];
    if (GetEnvironmentVariableA("COTOSTUDIO_JUCE8_REFRESH", off, sizeof(off)) && off[0] == '0') return;
    if (GetPropA(hwnd, refresh_proc_prop) || GetWindowThreadProcessId(hwnd, NULL) != GetCurrentThreadId()) return;
    old = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (!old) return;
    SetPropA(hwnd, refresh_proc_prop, (HANDLE)old);
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)refresh_proc);
    SetPropA(hwnd, refresh_step_prop, (HANDLE)0);
    SetTimer(hwnd, REFRESH_TIMER, refresh_delays[0], NULL);
}

static HRESULT STDMETHODCALLTYPE for_composition(IDXGIFactory2 *factory, IUnknown *device,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output, IDXGISwapChain1 **out)
{
    struct match m;
    DXGI_SWAP_CHAIN_DESC1 copy = *desc;
    HRESULT hr;
    m.width = desc->Width; m.height = desc->Height; m.found = NULL; m.juce = NULL;
    EnumThreadWindows(GetCurrentThreadId(), match_window, (LPARAM)&m);
    if (m.juce) m.found = m.juce;
    if (getenv_debug())
    {
        char l[128];
        char cls[32] = "";
        if (m.found) GetClassNameA(m.found, cls, sizeof(cls));
        wsprintfA(l, "COTO composition %ux%u -> %p %s\n", desc->Width, desc->Height, m.found, cls);
        OutputDebugStringA(l);
    }
    if (!m.found) return DXGI_ERROR_INVALID_CALL;
    copy.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = ((for_hwnd_fn)factory->lpVtbl->CreateSwapChainForHwnd)(factory, device, m.found, &copy, NULL, output, out);
    if (SUCCEEDED(hr) && !real_present1)
    {
        void **slot = (void **)&(*out)->lpVtbl->Present1;
        DWORD old;
        if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
        {
            real_present1 = (present1_fn)*slot;
            *slot = (void *)present1;
            VirtualProtect(slot, sizeof(*slot), old, &old);
        }
    }
    if (SUCCEEDED(hr))
    {
        if (!real_release)
        {
            void **slot = (void **)&(*out)->lpVtbl->Release;
            real_release = (release_fn)*slot;
            patch(slot, (void *)release_chain);
        }
        bind_chain(*out, m.found);
        keep_fresh(m.found);
    }
    if (SUCCEEDED(hr))
    {
        IDXGISwapChain2 *chain2;
        if (SUCCEEDED(IDXGISwapChain1_QueryInterface(*out, &IID_IDXGISwapChain2, (void **)&chain2)))
        {
            patch((void **)&chain2->lpVtbl->GetFrameLatencyWaitableObject, (void *)latency_object);
            IDXGISwapChain2_Release(chain2);
        }
    }
    return hr;
}


/* JUCE ticks its painting from the monitor its window is on (MonitorFromWindow with
   MONITOR_DEFAULTTONULL). A yabridge editor is a Wine window embedded in the host's: Wine
   may place it on no monitor, and then JUCE never paints it again. Answer with the nearest
   monitor instead, for the plug-in that uses this dxgi (its import table is patched). */
static HMONITOR WINAPI monitor_from_window(HWND hwnd, DWORD flags)
{
    HMONITOR monitor = MonitorFromWindow(hwnd, flags);
    if (!monitor && flags == MONITOR_DEFAULTTONULL)
    {
        monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (getenv_debug()) OutputDebugStringA("COTO monitor: none -> nearest\n");
    }
    return monitor;
}

static void patch_imports(HMODULE module)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)module;
    IMAGE_NT_HEADERS *nt;
    IMAGE_DATA_DIRECTORY *dir;
    IMAGE_IMPORT_DESCRIPTOR *desc;
    if (!module || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (IMAGE_NT_HEADERS *)((BYTE *)module + dos->e_lfanew);
    dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir->VirtualAddress) return;
    for (desc = (IMAGE_IMPORT_DESCRIPTOR *)((BYTE *)module + dir->VirtualAddress); desc->Name; ++desc)
    {
        IMAGE_THUNK_DATA *thunk = (IMAGE_THUNK_DATA *)((BYTE *)module + desc->FirstThunk);
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)((BYTE *)module + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        if (lstrcmpiA((char *)module + desc->Name, "user32.dll")) continue;
        for (; thunk->u1.Function; ++thunk, ++names)
        {
            IMAGE_IMPORT_BY_NAME *name;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            name = (IMAGE_IMPORT_BY_NAME *)((BYTE *)module + names->u1.AddressOfData);
            if (!lstrcmpA((char *)name->Name, "MonitorFromWindow"))
                patch((void **)&thunk->u1.Function, (void *)monitor_from_window);
        }
    }
}

static void patch_caller(void *address)
{
    HMODULE module = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)address, &module))
        patch_imports(module);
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

HRESULT WINAPI CreateDXGIFactory(REFIID iid, void **out) { patch_caller(__builtin_return_address(0)); return create("CreateDXGIFactory", iid, out); }
HRESULT WINAPI CreateDXGIFactory1(REFIID iid, void **out) { patch_caller(__builtin_return_address(0)); return create("CreateDXGIFactory1", iid, out); }
HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID iid, void **out)
{
    create_factory2_fn fn = (create_factory2_fn)sym("CreateDXGIFactory2");
    HRESULT hr;
    patch_caller(__builtin_return_address(0));
    if (!fn) return E_FAIL;
    hr = fn(flags, iid, out);
    if (SUCCEEDED(hr)) patch_vtables((IUnknown *)*out);
    return hr;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(instance);
        InitializeCriticalSection(&frames_lock);
    }
    return TRUE;
}
