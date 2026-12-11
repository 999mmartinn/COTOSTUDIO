/* Minimal DirectComposition for JUCE 8 plug-ins under Wine, whose dcomp.dll is only stubs.
   JUCE builds device -> target(hwnd) -> visual -> swap chain and commits; the dxgi shim
   already binds that swap chain to the window, so these objects only have to exist. */
#define COBJMACROS
#include <windows.h>
#include <dcomp.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

struct object { void **vtbl; LONG refs; };

static HRESULT STDMETHODCALLTYPE not_implemented(void *self) { (void)self; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE ok(void *self) { (void)self; return S_OK; }
static ULONG STDMETHODCALLTYPE add_ref(struct object *self) { return InterlockedIncrement(&self->refs); }
static ULONG STDMETHODCALLTYPE release(struct object *self)
{
    ULONG refs = InterlockedDecrement(&self->refs);
    if (!refs) HeapFree(GetProcessHeap(), 0, self);
    return refs;
}
static HRESULT STDMETHODCALLTYPE query_interface(struct object *self, REFIID iid, void **out)
{
    (void)iid;
    add_ref(self);
    *out = self;
    return S_OK;
}

static void *device_vtbl[sizeof(IDCompositionDeviceVtbl) / sizeof(void *)];
static void *target_vtbl[sizeof(IDCompositionTargetVtbl) / sizeof(void *)];
static void *visual_vtbl[sizeof(IDCompositionVisualVtbl) / sizeof(void *)];

static struct object *make(void **vtbl)
{
    struct object *o = HeapAlloc(GetProcessHeap(), 0, sizeof(*o));
    if (o) { o->vtbl = vtbl; o->refs = 1; }
    return o;
}

static HRESULT STDMETHODCALLTYPE create_target(void *self, HWND hwnd, BOOL topmost, IDCompositionTarget **out)
{
    (void)self; (void)hwnd; (void)topmost;
    return (*out = (IDCompositionTarget *)make(target_vtbl)) ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE create_visual(void *self, IDCompositionVisual **out)
{
    (void)self;
    return (*out = (IDCompositionVisual *)make(visual_vtbl)) ? S_OK : E_OUTOFMEMORY;
}

static void fill(void **vtbl, size_t count, void *rest)
{
    size_t i;
    for (i = 0; i < count; ++i) vtbl[i] = rest;
    vtbl[0] = (void *)query_interface; vtbl[1] = (void *)add_ref; vtbl[2] = (void *)release;
}

static void init(void)
{
    static LONG done;
    if (InterlockedExchange(&done, 1)) return;
    fill(device_vtbl, ARRAY_SIZE(device_vtbl), (void *)ok);
    ((IDCompositionDeviceVtbl *)device_vtbl)->CreateTargetForHwnd = (void *)create_target;
    ((IDCompositionDeviceVtbl *)device_vtbl)->CreateVisual = (void *)create_visual;
    ((IDCompositionDeviceVtbl *)device_vtbl)->CreateSurface = (void *)not_implemented;
    ((IDCompositionDeviceVtbl *)device_vtbl)->CreateVirtualSurface = (void *)not_implemented;
    fill(target_vtbl, ARRAY_SIZE(target_vtbl), (void *)ok);
    fill(visual_vtbl, ARRAY_SIZE(visual_vtbl), (void *)ok);
}

HRESULT WINAPI DCompositionCreateDevice(IDXGIDevice *dxgi, REFIID iid, void **out)
{
    (void)dxgi; (void)iid;
    init();
    return (*out = make(device_vtbl)) ? S_OK : E_OUTOFMEMORY;
}
HRESULT WINAPI DCompositionCreateDevice2(IUnknown *device, REFIID iid, void **out) { return DCompositionCreateDevice(NULL, iid, out); }
HRESULT WINAPI DCompositionCreateDevice3(IUnknown *device, REFIID iid, void **out) { return DCompositionCreateDevice(NULL, iid, out); }
HRESULT WINAPI DCompositionCreateSurfaceHandle(DWORD access, SECURITY_ATTRIBUTES *sa, HANDLE *out) { return E_NOTIMPL; }
HRESULT WINAPI CreateEffectDescription(void *a, void *b) { return E_NOTIMPL; }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}
