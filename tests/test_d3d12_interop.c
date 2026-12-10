#include <stddef.h>
#include <stdint.h>

/*
 * Comprehensive Proton D3D12 <-> HIP interop + LUID + LmxxfNrRuntime test.
 * Tests:
 *   1. D3DKMTEnumAdapters2 + D3DKMTQueryAdapterInfo diagnostics
 *   2. DXGI AdapterLuid vs hipGetDevicePropertiesR0600 LUID
 *   3. D3D12CreateDevice (vkd3d-proton) -> CreateCommittedResource(SHARED) ->
 *      CreateSharedHandle -> hipImportExternalMemory -> hipExternalMemoryGetMappedBuffer
 *   4. D3D12CreateDevice -> CreateFence(SHARED) -> CreateSharedHandle ->
 *      hipImportExternalSemaphore
 */

typedef void *HANDLE;
typedef void *HMODULE;
typedef int BOOL;
typedef uint32_t DWORD;
typedef int32_t HRESULT;
typedef int32_t NTSTATUS;

#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define GENERIC_ALL 0x10000000u

__declspec(dllimport) HANDLE  __stdcall GetStdHandle(DWORD nStdHandle);
__declspec(dllimport) BOOL    __stdcall WriteFile(HANDLE hFile, const void *buf, DWORD len, DWORD *written, void *ovl);
__declspec(dllimport) HMODULE __stdcall LoadLibraryA(const char *name);
__declspec(dllimport) void *  __stdcall GetProcAddress(HMODULE mod, const char *name);
__declspec(dllimport) BOOL    __stdcall CloseHandle(HANDLE h);
__declspec(dllimport) void    __stdcall ExitProcess(uint32_t code);

static HANDLE g_out;

static void puts_raw(const char *s) {
    DWORD len = 0;
    while (s[len]) ++len;
    DWORD w = 0;
    WriteFile(g_out, s, len, &w, NULL);
}

static void put_u64_hex(uint64_t v) {
    static const char hex[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 16; ++i) buf[2 + i] = hex[(v >> (60 - i * 4)) & 0xF];
    buf[18] = '\0';
    puts_raw(buf);
}

static void put_i64(int64_t v) {
    char buf[32];
    int pos = 0;
    if (v < 0) { buf[pos++] = '-'; v = -v; }
    char tmp[24];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v > 0);
    while (n > 0) buf[pos++] = tmp[--n];
    buf[pos] = '\0';
    puts_raw(buf);
}

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

typedef struct { uint32_t LowPart; int32_t HighPart; } LUID;

/* ---- D3DKMT diagnostics ---- */
typedef struct {
    uint32_t hAdapter;
    LUID AdapterLuid;
    uint32_t NumOfSources;
    int32_t bPresentMoveRegionsPreferred;
} D3DKMT_ADAPTERINFO;
typedef struct {
    uint32_t NumAdapters;
    uint32_t _pad;
    D3DKMT_ADAPTERINFO *pAdapters;
} D3DKMT_ENUMADAPTERS2;
typedef struct {
    uint32_t hAdapter;
    uint32_t Type;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} D3DKMT_QUERYADAPTERINFO;
typedef struct {
    uint32_t PhysicalAdapterIndex;
    uint32_t VendorID, DeviceID, SubVendorID, SubSystemID, RevisionID, BusType;
} D3DKMT_QUERY_DEVICE_IDS;
typedef struct {
    uint32_t BusNumber, DeviceNumber, FunctionNumber;
} D3DKMT_ADAPTERADDRESS;

typedef NTSTATUS (__stdcall *pfn_D3DKMTEnumAdapters2)(D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS (__stdcall *pfn_D3DKMTQueryAdapterInfo)(const D3DKMT_QUERYADAPTERINFO *);

/* ---- DXGI / D3D12 minimal COM ---- */
typedef struct {
    uint16_t Description[128];
    uint32_t VendorId, DeviceId, SubSysId, Revision;
    size_t DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
    uint32_t Flags;
} DXGI_ADAPTER_DESC1;

typedef struct IDXGIAdapter1 IDXGIAdapter1;
typedef struct {
    HRESULT (__stdcall *QueryInterface)(IDXGIAdapter1 *, const void *, void **);
    uint32_t (__stdcall *AddRef)(IDXGIAdapter1 *);
    uint32_t (__stdcall *Release)(IDXGIAdapter1 *);
    void *pad[7];
    HRESULT (__stdcall *GetDesc1)(IDXGIAdapter1 *, DXGI_ADAPTER_DESC1 *);
} IDXGIAdapter1Vtbl;
struct IDXGIAdapter1 { const IDXGIAdapter1Vtbl *lpVtbl; };

typedef struct IDXGIFactory1 IDXGIFactory1;
typedef struct {
    HRESULT (__stdcall *QueryInterface)(IDXGIFactory1 *, const void *, void **);
    uint32_t (__stdcall *AddRef)(IDXGIFactory1 *);
    uint32_t (__stdcall *Release)(IDXGIFactory1 *);
    void *pad[9];
    HRESULT (__stdcall *EnumAdapters1)(IDXGIFactory1 *, uint32_t, IDXGIAdapter1 **);
} IDXGIFactory1Vtbl;
struct IDXGIFactory1 { const IDXGIFactory1Vtbl *lpVtbl; };

typedef struct {
    int32_t Type;
    int32_t CPUPageProperty;
    int32_t MemoryPoolPreference;
    uint32_t CreationNodeMask;
    uint32_t VisibleNodeMask;
} D3D12_HEAP_PROPERTIES;

typedef struct {
    int32_t Dimension;
    uint64_t Alignment;
    uint64_t Width;
    uint32_t Height;
    uint16_t DepthOrArraySize;
    uint16_t MipLevels;
    int32_t Format;
    uint32_t SampleCount;
    uint32_t SampleQuality;
    int32_t Layout;
    int32_t Flags;
} D3D12_RESOURCE_DESC;

typedef struct ID3D12Device ID3D12Device;
typedef struct {
    void *v[44];
} ID3D12DeviceVtbl;
struct ID3D12Device { const ID3D12DeviceVtbl *lpVtbl; };

/* vtable indices for ID3D12Device:
 *  2: Release
 * 27: CreateCommittedResource
 * 34: CreateSharedHandle
 * 36: CreateFence
 * 39: GetAdapterLuid
 */
typedef uint32_t (__stdcall *pfn_Release)(void *);
typedef HRESULT (__stdcall *pfn_CreateCommittedResource)(
    ID3D12Device *, const D3D12_HEAP_PROPERTIES *, uint32_t heapFlags,
    const D3D12_RESOURCE_DESC *, uint32_t initialState, const void *clearVal,
    const void *riid, void **ppResource);
typedef HRESULT (__stdcall *pfn_CreateSharedHandle)(
    ID3D12Device *, void *pObject, const void *pAttrs, DWORD access,
    const uint16_t *name, HANDLE *pHandle);
typedef HRESULT (__stdcall *pfn_CreateFence)(
    ID3D12Device *, uint64_t initialValue, uint32_t flags, const void *riid, void **ppFence);
typedef LUID *(__stdcall *pfn_GetAdapterLuid)(ID3D12Device *, LUID *out);

typedef HRESULT (__stdcall *pfn_CreateDXGIFactory1)(const void *, void **);
typedef HRESULT (__stdcall *pfn_D3D12CreateDevice)(void *pAdapter, uint32_t minFeatureLevel, const void *riid, void **ppDevice);

/* HIP external interop structs */
typedef struct {
    uint32_t type;
    union {
        int fd;
        struct { void *handle; const void *name; } win32;
        const void *nv;
    } handle;
    uint64_t size;
    uint32_t flags;
    uint32_t reserved[16];
} hipExternalMemoryHandleDesc;

typedef struct {
    uint64_t offset;
    uint64_t size;
    uint32_t flags;
    uint32_t reserved[16];
} hipExternalMemoryBufferDesc;

typedef struct {
    uint32_t type;
    union {
        int fd;
        struct { void *handle; const void *name; } win32;
        const void *nv;
    } handle;
    uint32_t flags;
    uint32_t reserved[16];
} hipExternalSemaphoreHandleDesc;

typedef int32_t (*pfn_hipInit)(uint32_t);
typedef int32_t (*pfn_hipSetDevice)(int32_t);
typedef int32_t (*pfn_hipGetDevicePropertiesR0600)(void *, int32_t);
typedef int32_t (*pfn_hipImportExternalMemory)(void **, const hipExternalMemoryHandleDesc *);
typedef int32_t (*pfn_hipExternalMemoryGetMappedBuffer)(void **, void *, const hipExternalMemoryBufferDesc *);
typedef int32_t (*pfn_hipDestroyExternalMemory)(void *);
typedef int32_t (*pfn_hipImportExternalSemaphore)(void **, const hipExternalSemaphoreHandleDesc *);
typedef int32_t (*pfn_hipDestroyExternalSemaphore)(void *);

static const uint8_t kIID_IDXGIFactory1[16] = {
    0x78, 0xae, 0x0a, 0x77, 0x6f, 0xf2, 0xba, 0x4d,
    0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87
};
/* IID_ID3D12Device = {189819f1-1db6-4b57-be54-1821339b85f7} */
static const uint8_t kIID_ID3D12Device[16] = {
    0xf1, 0x19, 0x98, 0x18, 0xb6, 0x1d, 0x57, 0x4b,
    0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7
};
/* IID_ID3D12Resource = {696442be-a72e-4059-bc79-5b5c98040fad} */
static const uint8_t kIID_ID3D12Resource[16] = {
    0xbe, 0x42, 0x64, 0x69, 0x2e, 0xa7, 0x59, 0x40,
    0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad
};
/* IID_ID3D12Fence = {0a753dcf-c4d8-4b91-adf6-be5a60d95a76} */
static const uint8_t kIID_ID3D12Fence[16] = {
    0xcf, 0x3d, 0x75, 0x0a, 0xd8, 0xc4, 0x91, 0x4b,
    0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76
};

void __stdcall mainCRTStartup(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    puts_raw("=== amdnr-linux D3D12 <-> HIP Interop Test ===\n");

    /* 1. D3DKMT diagnostics */
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    if (gdi) {
        pfn_D3DKMTEnumAdapters2 fn_ea = (pfn_D3DKMTEnumAdapters2)GetProcAddress(gdi, "D3DKMTEnumAdapters2");
        pfn_D3DKMTQueryAdapterInfo fn_qa = (pfn_D3DKMTQueryAdapterInfo)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
        D3DKMT_ADAPTERINFO ads[16];
        D3DKMT_ENUMADAPTERS2 ea = { 16, 0, ads };
        NTSTATUS st = fn_ea ? fn_ea(&ea) : -1;
        puts_raw("D3DKMTEnumAdapters2 status="); put_u64_hex((uint32_t)st);
        puts_raw(" count="); put_i64(ea.NumAdapters); puts_raw("\n");
        if (st == 0 && fn_qa) {
            for (uint32_t i = 0; i < ea.NumAdapters && i < 16; ++i) {
                uint64_t luid = ((uint64_t)(uint32_t)ads[i].AdapterLuid.HighPart << 32) | ads[i].AdapterLuid.LowPart;
                /* KMTQAITYPE_ADAPTERREGISTRYINFO = 8 -> WCHAR AdapterString[260] first */
                static uint16_t reginfo[260 * 4];
                zero_mem(reginfo, sizeof reginfo);
                D3DKMT_QUERYADAPTERINFO q = { ads[i].hAdapter, 8, reginfo, sizeof reginfo };
                NTSTATUS st_r = fn_qa(&q);
                char ascii[64];
                int k = 0;
                for (; k < 63 && reginfo[k]; ++k) ascii[k] = (char)(reginfo[k] & 0x7F);
                ascii[k] = '\0';
                puts_raw("  d3dkmt["); put_i64(i); puts_raw("] LUID="); put_u64_hex(luid);
                puts_raw(" st_reg="); put_u64_hex((uint32_t)st_r);
                puts_raw(" name='"); puts_raw(ascii); puts_raw("'\n");
            }
        }
    }

    /* 2. HIP init + properties */
    HMODULE hip = LoadLibraryA("amdhip64_7.dll");
    if (!hip) { puts_raw("FAIL: amdhip64_7.dll\n"); ExitProcess(1); }
    pfn_hipInit hipInit = (pfn_hipInit)GetProcAddress(hip, "hipInit");
    pfn_hipSetDevice hipSetDevice = (pfn_hipSetDevice)GetProcAddress(hip, "hipSetDevice");
    pfn_hipGetDevicePropertiesR0600 hipGetProp = (pfn_hipGetDevicePropertiesR0600)GetProcAddress(hip, "hipGetDevicePropertiesR0600");
    pfn_hipImportExternalMemory hipImportMem = (pfn_hipImportExternalMemory)GetProcAddress(hip, "hipImportExternalMemory");
    pfn_hipExternalMemoryGetMappedBuffer hipMapBuf = (pfn_hipExternalMemoryGetMappedBuffer)GetProcAddress(hip, "hipExternalMemoryGetMappedBuffer");
    pfn_hipDestroyExternalMemory hipDestroyMem = (pfn_hipDestroyExternalMemory)GetProcAddress(hip, "hipDestroyExternalMemory");
    pfn_hipImportExternalSemaphore hipImportSem = (pfn_hipImportExternalSemaphore)GetProcAddress(hip, "hipImportExternalSemaphore");
    pfn_hipDestroyExternalSemaphore hipDestroySem = (pfn_hipDestroyExternalSemaphore)GetProcAddress(hip, "hipDestroyExternalSemaphore");

    if (hipInit(0) != 0 || hipSetDevice(0) != 0) { puts_raw("FAIL: hipInit/hipSetDevice\n"); ExitProcess(2); }
    static uint8_t prop[4096];
    zero_mem(prop, sizeof prop);
    hipGetProp(prop, 0);
    uint64_t hip_luid = *(uint64_t *)(prop + 272);
    uint32_t hip_mask = *(uint32_t *)(prop + 280);
    puts_raw("HIP prop: "); puts_raw((const char *)prop);
    puts_raw(" LUID="); put_u64_hex(hip_luid); puts_raw(" mask="); put_i64(hip_mask); puts_raw("\n");

    /* 3. Find AMD DXGI adapter and create D3D12 device */
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    HMODULE d3d12 = LoadLibraryA("d3d12.dll");
    if (!dxgi || !d3d12) { puts_raw("FAIL: dxgi/d3d12 load\n"); ExitProcess(3); }
    pfn_CreateDXGIFactory1 fn_fac = (pfn_CreateDXGIFactory1)GetProcAddress(dxgi, "CreateDXGIFactory1");
    pfn_D3D12CreateDevice fn_dev = (pfn_D3D12CreateDevice)GetProcAddress(d3d12, "D3D12CreateDevice");

    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *amd_ad = NULL;
    HRESULT hr = fn_fac(kIID_IDXGIFactory1, (void **)&fac);
    puts_raw("CreateDXGIFactory1 hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr == 0 && fac) {
        for (uint32_t i = 0; i < 8; ++i) {
            IDXGIAdapter1 *ad = NULL;
            if (fac->lpVtbl->EnumAdapters1(fac, i, &ad) != 0 || !ad) break;
            DXGI_ADAPTER_DESC1 d;
            if (ad->lpVtbl->GetDesc1(ad, &d) == 0) {
                uint64_t luid = ((uint64_t)(uint32_t)d.AdapterLuid.HighPart << 32) | d.AdapterLuid.LowPart;
                puts_raw("  DXGI["); put_i64(i); puts_raw("] vid="); put_u64_hex(d.VendorId);
                puts_raw(" LUID="); put_u64_hex(luid); puts_raw("\n");
                if (d.VendorId == 0x1002u && !amd_ad) {
                    amd_ad = ad;
                    continue;
                }
            }
            ad->lpVtbl->Release(ad);
        }
    }

    ID3D12Device *dev = NULL;
    hr = fn_dev(amd_ad, 0xb000u /* D3D_FEATURE_LEVEL_11_0 */, kIID_ID3D12Device, (void **)&dev);
    puts_raw("D3D12CreateDevice hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr != 0 || !dev) ExitProcess(4);

    LUID dev_luid = {0, 0};
    ((pfn_GetAdapterLuid)dev->lpVtbl->v[43])(dev, &dev_luid);
    uint64_t d3d_luid = ((uint64_t)(uint32_t)dev_luid.HighPart << 32) | dev_luid.LowPart;
    puts_raw("D3D12 GetAdapterLuid = "); put_u64_hex(d3d_luid);
    puts_raw(d3d_luid == hip_luid ? " [EXACT MATCH WITH HIP!]\n" : " [MISMATCH WITH HIP!]\n");

    /* 4. Shared D3D12 Texture2D -> hipImportExternalMemory */
    D3D12_HEAP_PROPERTIES hp = { 1 /* DEFAULT */, 0, 0, 1, 1 };
    D3D12_RESOURCE_DESC td;
    zero_mem(&td, sizeof td);
    td.Dimension = 3; /* TEXTURE2D */
    td.Width = 256;
    td.Height = 256;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = 28; /* R8G8B8A8_UNORM */
    td.SampleCount = 1;
    td.Layout = 0; /* UNKNOWN */
    td.Flags = 4; /* ALLOW_UNORDERED_ACCESS */

    void *tex = NULL;
    hr = ((pfn_CreateCommittedResource)dev->lpVtbl->v[27])(
        dev, &hp, 1 /* D3D12_HEAP_FLAG_SHARED */, &td, 0, NULL, kIID_ID3D12Resource, &tex);
    puts_raw("CreateCommittedResource(SHARED TEX2D) hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr == 0 && tex) {
        HANDLE hTex = NULL;
        hr = ((pfn_CreateSharedHandle)dev->lpVtbl->v[31])(dev, tex, NULL, GENERIC_ALL, NULL, &hTex);
        puts_raw("CreateSharedHandle(TEX2D) hr="); put_u64_hex((uint32_t)hr);
        puts_raw(" handle="); put_u64_hex((uint64_t)(uintptr_t)hTex); puts_raw("\n");
        if (hr == 0 && hTex) {
            hipExternalMemoryHandleDesc emd;
            zero_mem(&emd, sizeof emd);
            emd.type = 5; /* hipExternalMemoryHandleTypeD3D12Resource */
            emd.handle.win32.handle = hTex;
            emd.size = 256 * 256 * 4;
            emd.flags = 1; /* dedicated */
            void *extMem = NULL;
            int32_t rc = hipImportMem(&extMem, &emd);
            puts_raw("hipImportExternalMemory(TEX2D) rc="); put_i64(rc);
            puts_raw(" extMem="); put_u64_hex((uint64_t)(uintptr_t)extMem); puts_raw("\n");
            if (rc == 0 && extMem) {
                hipDestroyMem(extMem);
            }
            CloseHandle(hTex);
        }
        ((pfn_Release)((*(void ***)tex)[2]))(tex);
    }

    /* 5. Shared D3D12 Buffer -> hipImportExternalMemory -> hipExternalMemoryGetMappedBuffer */
    D3D12_RESOURCE_DESC bd;
    zero_mem(&bd, sizeof bd);
    bd.Dimension = 1; /* BUFFER */
    bd.Width = 65536;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.Format = 0; /* UNKNOWN */
    bd.SampleCount = 1;
    bd.Layout = 1; /* ROW_MAJOR */
    bd.Flags = 4; /* ALLOW_UNORDERED_ACCESS */

    void *buf = NULL;
    hr = ((pfn_CreateCommittedResource)dev->lpVtbl->v[27])(
        dev, &hp, 1 /* D3D12_HEAP_FLAG_SHARED */, &bd, 0, NULL, kIID_ID3D12Resource, &buf);
    puts_raw("CreateCommittedResource(SHARED BUFFER) hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr == 0 && buf) {
        HANDLE hBuf = NULL;
        hr = ((pfn_CreateSharedHandle)dev->lpVtbl->v[31])(dev, buf, NULL, GENERIC_ALL, NULL, &hBuf);
        puts_raw("CreateSharedHandle(BUFFER) hr="); put_u64_hex((uint32_t)hr);
        puts_raw(" handle="); put_u64_hex((uint64_t)(uintptr_t)hBuf); puts_raw("\n");
        if (hr == 0 && hBuf) {
            hipExternalMemoryHandleDesc emd;
            zero_mem(&emd, sizeof emd);
            emd.type = 5;
            emd.handle.win32.handle = hBuf;
            emd.size = 65536;
            void *extMem = NULL;
            int32_t rc = hipImportMem(&extMem, &emd);
            puts_raw("hipImportExternalMemory(BUFFER) rc="); put_i64(rc); puts_raw("\n");
            if (rc == 0 && extMem) {
                hipExternalMemoryBufferDesc mbd;
                zero_mem(&mbd, sizeof mbd);
                mbd.offset = 0; mbd.size = 65536;
                void *dptr = NULL;
                int32_t mrc = hipMapBuf(&dptr, extMem, &mbd);
                puts_raw("hipExternalMemoryGetMappedBuffer rc="); put_i64(mrc);
                puts_raw(" ptr="); put_u64_hex((uint64_t)(uintptr_t)dptr); puts_raw("\n");
                hipDestroyMem(extMem);
            }
            CloseHandle(hBuf);
        }
        ((pfn_Release)((*(void ***)buf)[2]))(buf);
    }

    /* 6. Shared D3D12 Fence -> hipImportExternalSemaphore */
    void *fence = NULL;
    hr = ((pfn_CreateFence)dev->lpVtbl->v[36])(dev, 0, 1 /* D3D12_FENCE_FLAG_SHARED */, kIID_ID3D12Fence, &fence);
    puts_raw("CreateFence(SHARED) hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr == 0 && fence) {
        HANDLE hFence = NULL;
        hr = ((pfn_CreateSharedHandle)dev->lpVtbl->v[31])(dev, fence, NULL, GENERIC_ALL, NULL, &hFence);
        puts_raw("CreateSharedHandle(FENCE) hr="); put_u64_hex((uint32_t)hr);
        puts_raw(" handle="); put_u64_hex((uint64_t)(uintptr_t)hFence); puts_raw("\n");
        if (hr == 0 && hFence) {
            hipExternalSemaphoreHandleDesc esd;
            zero_mem(&esd, sizeof esd);
            esd.type = 4; /* hipExternalSemaphoreHandleTypeD3D12Fence */
            esd.handle.win32.handle = hFence;
            void *extSem = NULL;
            int32_t rc = hipImportSem(&extSem, &esd);
            puts_raw("hipImportExternalSemaphore(FENCE) rc="); put_i64(rc);
            puts_raw(" extSem="); put_u64_hex((uint64_t)(uintptr_t)extSem); puts_raw("\n");
            if (rc == 0 && extSem) {
                hipDestroySem(extSem);
            }
            CloseHandle(hFence);
        }
        ((pfn_Release)((*(void ***)fence)[2]))(fence);
    }

    puts_raw("=== INTEROP TEST DONE ===\n");
    ExitProcess(0);
}
